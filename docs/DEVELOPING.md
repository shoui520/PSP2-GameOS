# Developing Homebrew for GameOS

This guide covers how to build PS Vita homebrew that integrates with GameOS, takes full advantage of its memory and GPU environment, and remains compatible with stock 3.60 and 3.65 Enso.

For low-level kernel and patch internals, see [ARCHITECTURE.md](ARCHITECTURE.md). For the full SDK symbol and ABI reference, see [sdk/README.md](../sdk/README.md).

---

## 1. How GameOS Differs from Stock Vita OS

When your application runs inside GameOS, the kernel has warm-rebooted into a stripped single-app configuration:

- **More RAM and linear VRAM:** Up to **482 MiB** of contiguous `USER_RW` Main RAM (vs. 256–365 MiB on stock) and **128 MiB** of contiguous, linearly mapped `USER_CDRAM_RW` (`0x60000000..0x67FFFFFF`, vs. 112 MiB split on stock).
- **Locked maximum clocks:** Clocks are fixed from boot at **ARM 500 (494) MHz, BUS 222 MHz, GPU 222 MHz, GPU XBAR 166 MHz**, and remain locked across process creation without needing `scePowerSet*ClockFrequency()` calls.
- **No `SceShell` or `SceCommonDialog`:** System dialogs (`SceMsgDialog`, `SceImeDialog`, `SceSaveDataDialog`, etc.) are not available inside GameOS. Any stock-OS dialogs must be shown **before** booting into GameOS.
- **Native Suspend/Resume & OSD Menu:** Short-pressing `POWER` enters native hardware Suspend/Resume (with built-in SD2Vita wake and universal `SceIofilemgr` FD preservation). Pressing `PS` opens the GameOS OSD menu (Save State, Performance HUD, Brightness, Exit GameOS) with native `SceCtrl`/`SceTouch` input hijacking. Pressing `L + PS + SELECT` triggers the hardware escape hatch back to stock Enso even if an application hangs.
- **Isolated `taiHEN`:** GameOS runs its own plugin config at `ur0:gameos/tai.txt` (automatically inheriting `kubridge.skprx`, `fd_fix.skprx`, and `CapUnlocker.skprx` if present in `ur0:tai/`; `SceIofilemgr` already includes a built-in universal FD-preservation patch across suspend/resume).

---

## 2. Choosing a Profile

GameOS provides four profiles (`GameosProfile`) trading off Main RAM against the 26 MiB Venezia `PhyCont` partition and the `SceNetPs` kernel networking stack:

| Profile | Main RAM | PhyCont | Kernel (`KD`) | CDRAM | When to use |
| --- | ---: | ---: | ---: | ---: | --- |
| `GAMEOS_PROFILE_DEFAULT` | **482 MiB** | 1 MiB | 24 MiB | 128 MiB | Most games, ports, and emulators that want maximum Main RAM. |
| `GAMEOS_PROFILE_VENEZIA` | **457 MiB** | 26 MiB | 24 MiB | 128 MiB | Apps using Venezia hardware video decoding (`SceAvcodec` / `SceVideodec` / `SceAvPlayer`) or large `PhyCont` allocations. |
| `GAMEOS_PROFILE_NETWORK` | **480 MiB** | 1 MiB | 26 MiB | 128 MiB | Apps that require an active BSD/loopback socket stack (`SceNetPs`, `lo0 = 127.0.0.1`) rather than offline `ENETDOWN` stubs. |
| `GAMEOS_PROFILE_VENEZIA_NETWORK` | **455 MiB** | 26 MiB | 26 MiB | 128 MiB | Apps that need both Venezia hardware video (`26 MiB` PhyCont) and `SceNetPs`. |

Pick the smallest profile that meets your needs—`GAMEOS_PROFILE_DEFAULT` gives the largest Main RAM budget.

---

## 3. Integrating the GameOS SDK

The GameOS SDK (`sdk/`, distributed prebuilt in `dist/sdk/`) lets a single VPK run normally on stock Vita OS (even if GameOS is not installed), detect whether it is already inside GameOS, and prompt the user to warm-boot directly into GameOS from LiveArea.

All kernel syscalls (`GameosLoader`, `GameosRuntime`) and `SceCommonDialog` are linked **weakly**, so linking `GameOS::sdk` never prevents your VPK from launching on a stock console without GameOS.

Both **`SAFE`** and **`UNSAFE`** homebrew are supported: `gameos_loader.skprx` handles `ur0:gameos/` checks and `boot.cfg` writes in kernel context.

### CMake Setup

Using the repository directly:

```cmake
add_subdirectory(path/to/PSP2-GameOS/sdk ${CMAKE_CURRENT_BINARY_DIR}/gameos_sdk)
target_link_libraries(my_app GameOS::sdk)
```

Or using the prebuilt `dist/sdk/` package:

```cmake
add_library(GameOS::sdk STATIC IMPORTED)
set_target_properties(GameOS::sdk PROPERTIES
  IMPORTED_LOCATION "${GAMEOS_SDK_DIR}/lib/libgameos_sdk.a"
  INTERFACE_INCLUDE_DIRECTORIES "${GAMEOS_SDK_DIR}/include"
  INTERFACE_LINK_LIBRARIES
    "SceAppMgr_stub;SceCommonDialog_stub_weak;SceDisplay_stub;SceGxm_stub;SceIofilemgr_stub;SceKernelThreadMgr_stub;SceSysmem_stub"
)
target_link_libraries(my_app GameOS::sdk)
```

### Quick Start: Self-Booting Early in `main()`

Call `gameosSdkBootSelf()` near the start of `main()`, **before** initializing `SceGxm`/`vitaGL` or allocating large heaps:

```c
#include "gameos_sdk.h"

int main(void)
{
	if (!gameosSdkIsGameOS()) {
		int ret = gameosSdkBootSelf(GAMEOS_PROFILE_DEFAULT);
		/*
		 * If confirmed, the system warm-reboots into GameOS and never returns.
		 * If the user declines, or GameOS is not installed, execution continues
		 * here on stock Vita OS (you can fall back to stock mode or exit).
		 */
		(void)ret;
	}

	/* Normal application startup */
	...
}
```

What `gameosSdkBootSelf()` does automatically on stock Vita OS:
1. Checks whether GameOS and the requested profile are installed and `ur0:tai/gameos_loader.skprx` is active.
2. If GameOS is missing, inactive, or outdated, shows a native stock-OS `SceMsgDialog` explaining how to install or update via the GameOS app and returns the corresponding negative `GameosSdkErr`.
3. Otherwise, displays a native stock-OS Yes/No prompt naming your app (resolved from `param.sfo`) and explaining that pressing Power exits GameOS.
4. On Yes, writes `ux0:app/<TITLEID>/eboot.bin` to `ur0:gameos/boot.cfg` and triggers the warm-reset into GameOS.

Inside GameOS, `gameosSdkIsGameOS()` returns `1` and all boot functions immediately return `GAMEOS_SDK_ALREADY_IN_GAMEOS` (`1`) without touching `SceCommonDialog` or `SceGxm`.

### Booting from an Existing Render Loop or Custom UI

If your app already owns an active `SceGxm` / `vitaGL` display queue (for example, triggering GameOS from an in-game menu button), use `gameosSdkBootEx()` with `GameosSdkBootOptions`:

```c
static void present_frame(void *userdata)
{
	(void)userdata;
	vglSwapBuffers(GL_TRUE);
}

static void launch_in_gameos(void)
{
	GameosSdkBootOptions opt;
	gameosSdkBootOptionsInit(&opt, GAMEOS_PROFILE_DEFAULT);
	opt.present_cb = present_frame;
	/* Optional: override display name or SELF path */
	/* opt.game_name = "My Homebrew"; */
	/* opt.self_path = "ux0:app/MYAPP0001/eboot.bin"; */

	int ret = gameosSdkBootEx(&opt);
	if (ret == GAMEOS_SDK_ERR_CANCELED) {
		/* User selected No */
	}
}
```

- When `present_cb` is `NULL`, the SDK spins up and tears down a transient double-buffered `SceGxm` context just for the stock-OS dialog.
- When `present_cb` is set, the SDK drives `sceCommonDialogUpdate()` inside your existing display loop.
- Set `opt.flags = GAMEOS_SDK_BOOT_FLAG_NO_DIALOG` if you render your own UI and want to check `gameosSdkCheckInstallStatus(profile)` and boot silently without SDK dialogs.

See [sdk/example/main.c](../sdk/example/main.c) and [sdk/example/CMakeLists.txt](../sdk/example/CMakeLists.txt) for a complete minimal project.

---

## 4. Allocating the Extra RAM

Do not hardcode GameOS memory sizes—query `sceKernelGetFreeMemorySize()` at startup so the same binary adapts cleanly to stock OS and any GameOS profile:

```c
#include <psp2/kernel/sysmem.h>

SceKernelFreeMemorySizeInfo mem = { .size = sizeof(mem) };
sceKernelGetFreeMemorySize(&mem);
/* mem.size_user  -> available USER_RW Main RAM (bytes) */
/* mem.size_cdram -> available USER_CDRAM_RW VRAM (bytes) */
/* mem.size_phycont -> available USER_MAIN_PHYCONT_RW (bytes) */
```

### VitaSDK `newlib` Heap (`malloc` / `new`)

VitaSDK's `newlib` calls `_init_vita_heap()` **before `main()`** and allocates a single `USER_RW` block of **128 MiB** by default (or `_newlib_heap_size_user` if you define it).

> **Watch out:** Do not hardcode `_newlib_heap_size_user` to a GameOS-only size (such as `400 * 1024 * 1024`). Because `_init_vita_heap()` runs before `main()`, that allocation will fail when launching from stock Vita OS before `gameosSdkBootSelf()` ever gets a chance to run.

Instead, use either pattern:

- **Keep `_newlib_heap_size_user` stock-safe** and allocate large pools directly via `sceKernelAllocMemBlock(..., SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, ...)` sized from `sceKernelGetFreeMemorySize()` after `gameosSdkBootSelf()` (single contiguous blocks up to ~440+ MiB succeed on `GAMEOS_PROFILE_DEFAULT`).
- **Or dynamically size the `newlib` heap** by overriding `_init_vita_heap()` to query `sceKernelGetFreeMemorySize()`, leaving 32–64 MiB of headroom for thread stacks, modules, and GPU/audio buffers.

### `SceLibc` Heap

If your project links `SceLibc` (e.g. Android/ARM ports using `kubridge` + `SceLibc`), enable dynamic growth so `malloc()` expands across `USER_RW` blocks on demand:

```c
unsigned int sceLibcHeapExtendedAlloc = 1;
unsigned int sceLibcHeapSize = SCE_LIBC_HEAP_SIZE_EXTENDED_ALLOC_NO_LIMIT;
```

---

## 5. Graphics (`SceGxm`, `vitaGL`, and Shaders)

### User Virtual Address Ceilings (`USER_RW` vs. `USER_RW_UNCACHE`)

User virtual address space limits in GameOS (3.650.011-CEX):

| Memblock Type | Virtual Address Range | VA Ceiling | SGX543 Bus Path |
| --- | --- | ---: | --- |
| `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW` (cached) | `0x81000000..0xCFFFFFFF` | **1,264 MiB** | `TA_ACP` (Cortex-A9 SCU/PL310 coherent) |
| `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE` | `0x69000000..0x7FFFFFFF` | **368 MiB** | `TA_LPDDR0` (direct LPDDR2, non-ACP) |
| `SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW` | `0x60000000..0x67FFFFFF` | **128 MiB** | `GPU Xbar` (dedicated CDRAM) |

GameOS expands `SceKernelUserUncache` from 256 MiB to **368 MiB** (reclaiming 112 MiB of the unused `SceKernelUserCDialogNC` window inside SGX543 Heap 20, aligned to `TinyPartitionInitRaw`'s 16 MiB granularity). Static GPU-read assets (textures, static VBOs/IBOs, ring buffers) benefit from `USER_RW_UNCACHE` up to 368 MiB because SGX543 bypasses `TA_ACP` and avoids Cortex-A9 L1/L2 snoop contention. Dynamic CPU-read/write buffers—or single allocations exceeding 368 MiB—should use cached `USER_RW` (`vglUseCachedMem(GL_TRUE)`). `SceGpuEs4` automatically sizes its SGX543 page-table pools for the active profile's Main + 128 MiB CDRAM partitions.

### Hardware Superpages (ARMv7 16 MiB Supersections & SGX543 4 MiB GPU Pages)

Allocations `>= 4 MiB` and `>= 16 MiB` in `USER_RW`, `USER_RW_UNCACHE`, and `USER_CDRAM_RW` (without explicit `SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT`) are automatically promoted by `SceSysmem` to 4 MiB / 16 MiB VA and PA alignment, with transparent fallback to 1 MiB under fragmentation:

- **Cortex-A9 CPU MMU:** Contiguous 16 MiB-aligned ranges map as **ARMv7 16 MiB Supersections**, expanding L1 TLB coverage by 16× over 1 MiB sections across large heaps and frame arenas.
- **SGX543 GPU MMU:** Mapped 4 MiB-aligned GPU ranges automatically use `SceGpuEs4`'s **4 MiB variable page size** (`pageShift = 22`, 1 PTE / 16 B page table per 4 MiB PDE instead of 1,024 × 4 KiB PTEs / 4 KiB page table), reducing SGX543 TLB pressure and GPU page-table pool consumption. To maximize superpage coverage, allocate large heaps and GPU pools in multiples of 4 MiB or 16 MiB rather than many small scattered memblocks.

### Recommended `vitaGL` Configuration

- **`VGL_MEM_RAM` & `vglUseCachedMem()`:** With the default `vglUseCachedMem(GL_FALSE)` (`USER_RW_UNCACHE`), upstream `vitaGL` clamps `VGL_MEM_RAM` to **200 MiB** (`0xC800000`) to stay inside stock firmware's 256 MiB uncached VA window (custom `SceGxm` allocators or builds raising that cap can use up to ~364 MiB of GameOS's 368 MiB `SceKernelUserUncache` window). Enable `vglUseCachedMem(GL_TRUE)` before `vglInit*()` if you want upstream `vitaGL` to back `VGL_MEM_RAM` with cached `USER_RW` beyond 200 MiB (1,264 MiB VA ceiling) or need CPU-cached GPU buffers.
- **`VGL_MEM_PHYCONT`:** `vglInitExtended()` / `vglInitWithCustomThreshold()` automatically queries `sceKernelGetFreeMemorySize().size_phycont` (1 MiB on Default / Networking profiles, 26 MiB on Venezia profiles). To leave `PhyCont` unallocated by `vitaGL` (for example, to reserve it for `SceAvcodec` or skip the 1 MiB pool), pass a `phycont_threshold` via `vglInitWithCustomThreshold()` or `size_phycont = 0` via `vglInitWithCustomSizes()`.
- **`vglUseExtraMem()`:** Controls whether `vitaGL` may spill over into the `sceGxm`-mapped `newlib` heap (`VGL_MEM_EXTERNAL`) once all internal mempools (`VRAM`, `RAM`, `PHYCONT`, `BUDGET`) are exhausted (default: `GL_TRUE`). Pass `vglUseExtraMem(GL_FALSE)` only if you want to keep GPU allocations strictly out of your `newlib` CPU heap.

```c
#include <vitaGL.h>

if (gameosSdkIsGameOS()) {
	/* Bypass upstream vitaGL's 200 MiB uncached VGL_MEM_RAM clamp to use GameOS Main RAM */
	vglUseCachedMem(GL_TRUE);
}
/* Optional: set GL_FALSE to forbid vitaGL spillover into the newlib CPU heap */
vglUseExtraMem(GL_TRUE);

/* Leave 32 MiB of USER_RW free outside vitaGL's RAM pool (PhyCont auto-sized from free memory) */
vglInitExtended(0, 960, 544, /* ram_threshold */ 32 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE);
```

Adjust `ram_threshold` (or use `vglInitWithCustomThreshold()` to also set `cdram_threshold` / `phycont_threshold`) to leave enough unmapped `USER_RW` for your CPU heap and assets.

### Linear 128 MiB CDRAM

On stock firmware, CDRAM is capped at 112 MiB for games and wraps discontinuously across the 16 MiB boundary. In GameOS, the full **128 MiB** (`0x60000000..0x67FFFFFF`) is linearly mapped for both CPU and SGX543 (`sceGxmMapMemory()`), so large contiguous `USER_CDRAM_RW` allocations work across the entire 128 MiB pool.

### Runtime Shaders (`SceShaccCg`)

Loading `ur0:data/libshacccg.suprx` via `sceKernelLoadStartModule()` works out of the box in GameOS (including under `SAFE` homebrew and `vitaGL`).

---

## 6. Available vs. Omitted OS Services

| Subsystem | Status in GameOS | Notes for Developers |
| --- | --- | --- |
| Display, `SceGxm`, `SceShaccCg` | **Available** | Full 128 MiB linear CDRAM, SGX543 @ 222 MHz. |
| `SceCtrl`, `SceTouch`, `SceMotion` | **Available** | Built-in buttons, touchscreens, gyro/accel work normally. |
| `SceAudio`, `SceNgs`, `SceAVConfig` | **Available** | Speaker/headphone routing, hardware volume, and brightness work natively. |
| `SceAvcodec`, `SceVideodec`, `SceAvPlayer` | **Profile-dependent** | Requires `GAMEOS_PROFILE_VENEZIA` or `GAMEOS_PROFILE_VENEZIA_NETWORK` for 26 MiB `PhyCont`. |
| `SceNet`, `SceLibNetCtl` | **Profile-dependent** | On **Default/Venezia**, `SceNet` loads cleanly via an offline stub returning `SCE_NET_ERROR_ENETDOWN` (`0x80410132`) and `SceLibNetCtl` reports `DISCONNECTED`. On **Networking** profiles, `SceNetPs` is active with loopback (`lo0 = 127.0.0.1`) and unlocked CEX ports; Wi-Fi hardware (`SceWlanBt`) remains omitted. |
| Storage (`ux0:`, `uma0:`, `ur0:`), `SceFios2`, `ScePfsMgr` | **Available** | SD2Vita mounts as `ux0:`, Sony Memory Card as `uma0:`. Direct `ux0:data/` I/O works without FIOS2 blacklist interference. 9-character `[0-9A-Za-z_-]` Title IDs are accepted. |
| `ScePaf`, `SceShellSvc` (`SceShellUtil`, `ScePromoterUtil`, `SceNotificationUtil`) | **Safe error stubs** | `SceShell` is absent; `SceShellSvc` returns clean IPMI errors instead of crashing, and `SceBt` is stubbed so `ScePaf` loads cleanly. Check return values rather than assuming Shell IPC succeeds. |
| `SceCommonDialog` | **Unavailable** | **Never call inside GameOS.** Gate all system dialogs with `if (!gameosSdkIsGameOS())`. |
| `SceWlan`, `SceBt`, `SceHid`, `SceCamera`, `SceAudioIn`, `SceCompat`, `SceUdcd`, `SceMtpIf`, `SceUsb*` | **Stubbed (`ENODEV`)** | User syscalls return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) so binaries linking these modules still launch; `sceUdcdGetDeviceState()` reports cable disconnected. |
| `ScePower` sleep / standby | **Available** | Short-pressing `POWER` suspends and resumes natively with SD2Vita, audio/display, and open file descriptors preserved. |

---

## 7. Debugging & Diagnostics

### In-Game Hotkeys

- **`PS`**: Open/close the GameOS OSD menu (Resume Game, Save State Slots 1–4, Performance HUD, Brightness, Exit GameOS) with input hijacked from the application.
- **`POWER` (short press)**: Native Suspend / Resume.
- **`L + PS + SELECT`**: Universal hardware escape hatch to cold-reset back to stock Enso (operates at `SceCtrl` IRQ callback level with a 1.5 s `SceSyscon` reset fallback).
- **`SELECT + UP`**: Toggle the live overlay HUD (per-core CPU load, Game Main RAM and CDRAM usage, battery, local time, FPS).
- **`VOL+` / `VOL-`**: Adjust system volume (hold both ~0.8 s to toggle mute).
- **`SELECT + LEFT` / `SELECT + RIGHT`**: Adjust display brightness.

### Logs and Crashdumps

GameOS automatically writes diagnostic logs to both `ux0:data/` and `ur0:gameos/` on every boot:

- **Boot & memory log:** `ux0:data/gameos_log.txt` (mirror: `ur0:gameos/gameos_log.txt`) — records loaded modules, active `taiHEN` plugins (`kubridge`, `fd_fix`, `CapUnlocker`), live clocks, storage mounts, and pre-/post-launch memory budgets.
- **Crashdump:** `ux0:data/gameos_crash.txt` (mirror: `ur0:gameos/gameos_crash.txt`) — on any unhandled user exception or GPU crash, GameOS freezes the process, displays an on-screen crashdump (`GameOS` header, ARM registers `r0`–`pc`/`cpsr`, `DFSR`/`DFAR`/`IFSR`/`IFAR`, resolved module + segment offset for `PC`/`LR`, stack dump, and return-address candidates), writes the report to disk, and waits for `X`/`O`/`START`/`POWER` before rebooting to stock Enso.

You can map the resolved `seg0 + 0x...` `PC`/`LR` and backtrace offsets directly to source lines using your unstripped `.elf`:

```sh
arm-vita-eabi-addr2line -e build/my_app -f -p 0x00012345
```

### Custom `taiHEN` Plugins in GameOS

If your homebrew relies on a custom kernel or user plugin, add it to `ur0:gameos/tai.txt` (GameOS ignores `ur0:tai/config.txt` and `ux0:tai/config.txt` to avoid loading shell plugins or conflicting patches). Keep kernel plugins lightweight—non-networking profiles have a 24 MiB `KD` budget.
