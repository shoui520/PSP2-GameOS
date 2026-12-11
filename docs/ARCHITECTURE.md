# GameOS

## 1. Architecture Summary

GameOS is a volatile second-stage re-bootstrap of the `3.600.011-CEX` (`0x03600011`) or `3.650.011-CEX` (`0x03650011`) PSP2 Kernel into a single-application execution environment with profile-selectable physical memory layouts, linear CDRAM virtual addressing, locked maximum hardware clocks (`500 / 222 / 222 / 166 MHz`), native Suspend/Resume, and bare-metal LZ4 save states.

- **Target platform:** PSP2 (`vita` / `dolce`), firmware `3.600.011-CEX` (`0x03600011`) and `3.650.011-CEX` (`0x03650011`).
- **On-disk footprint:** `ur0:gameos/` (firmware-matched patched `NSKBL` binaries, boot bundles, kernel/user modules, boot configurations, `.fw_target` marker, isolated `taiHEN`) and universal `ur0:tai/gameos_loader.skprx`. `os0:` and the eMMC MBR are unmodified. Save states are stored under `ux0:gameos/savestates/<TITLEID>/`.
- **Session lifecycle:** Entry occurs via SKBL warm-reset resume (`gameosLoaderBoot` for cold launch or `gameosLoaderLoadState` for state restoration); short-pressing `POWER` enters native hardware Suspend/Resume; session exit occurs via the `PS`-button OSD menu, process exit, or the universal `L + PS + SELECT` hardware escape hatch (`scePowerRequestColdReset()` / `sceSysconResetDevice()`).

```text
Stock 3.60 / 3.65 Enso
  └─ gameos_loader.skprx (syscall gameosLoaderBoot; verifies ur0:gameos/.fw_target vs host FW)
       ├─ Stage 1 MiB PhyCont buffer (trampoline, L1 table, PowerMonitorState, SceKblParam, nsbl*.bin, boot_bundle*.bin)
       ├─ Hook SceSysconForDriver_E26488B9 (scratchpad 0x0C -> stage_pa + 0x8000)
       └─ ScePowerForDriver_2875994B() (soft reset)
            └─ SKBL compatSramResume (4 cores, VA == PA == stage_pa)
                 └─ trampoline.S (MMU off, 4-core barrier, copy KBLParam / nsbl / bundle)
                      └─ Patched nsbl*.bin @ 0x51000000 + nsbl_hooks.bin @ 0x51200000
                           ├─ In-RAM overlay: SceSysmem, SceSblACMgr, SceSdif, SceSdstor, SceSblAuthMgr, SceSysStateMgr, SceProcessmgr
                           └─ SceSysStateMgr unmaps 0x51000000..0x51FFFFFF, executes ur0:gameos/psp2config.txt (or psp2cfg_n.txt)
                                └─ gameos_stubs -> 25 core drivers (+ SceNetPs in Networking profiles) -> isolated taiHEN -> gameos.skprx
                                     └─ Mount ux0:/uma0:, init RTC/AVConfig/overlay/crash handler, launch target SELF
```

---

## 2. Warm-Reset Boot Chain

### 2.1 Staging Buffer Layout

`boot/loader/gameos_loader.c` allocates 2 MiB via `SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW` and aligns the physical base upward to a 1 MiB boundary (`stage_pa`). The loader enforces `0x40200000 <= stage_pa < 0x50000000` to satisfy SKBL `suspendinfo_adr` bounds and keep the staging window disjoint from `0x40200100` (`SceKblParam`) and `0x51000000..0x51FFFFFF` (NSKBL).

| Offset | Size | Structure / Payload |
| --- | ---: | --- |
| `+0x00000` | `0x04000` | `trampoline.bin` (ARMv7 4-core resume entry) |
| `+0x04000` | `0x04000` | ARMv7 L1 short-descriptor section table (16 KiB aligned) |
| `+0x08000` | `0x00068` | `GameosPowerMonitorState` |
| `+0x08100` | `0x00040` | `KblResumeInfo` scratch target |
| `+0x08200` | `0x00020` | `GameosTrampolineHeader` |
| `+0x08400` | `0x00200` | Sanitized `SceKblParam` |
| `+0x10000` | `<= 0x30000` | Patched `nsbl*.bin` (`0x28088` bytes) |
| `+0x40000` | `<= 0xC0000` | `boot_bundle*.bin` (`nsbl_hooks.bin` + 9 packed fSELFs) |

### 2.2 L1 Translation Table & CP15 Resume Context

`build_l1_table()` populates 1 MiB section descriptors with `DESC_NORMAL_NC_EXEC = 0x00091402` (`NS=1, S=1, TEX=001, AP[0]=1, C=0, B=0`, executable) and `DESC_DEVICE_E20 = 0xE2090402`:

| L1 Index | Virtual Range | Physical Range | Descriptor |
| --- | --- | --- | --- |
| `0x1F0` | `0x1F000000..0x1F0FFFFF` | `0x1F000000..0x1F0FFFFF` | `0x1F091402` (Compat SRAM 1:1) |
| `0x800` | `0x80000000..0x800FFFFF` | `0x1F000000..0x1F0FFFFF` | `0x1F091402` (Compat SRAM alias) |
| `0xE20` | `0xE2000000..0xE20FFFFF` | `0xE2000000..0xE20FFFFF` | `0xE2090402` (Device MMIO) |
| `stage_pa >> 20` | `stage_pa..stage_pa+0xFFFFF` | 1:1 | `stage_pa \| 0x00091402` |
| `0x402` | `0x40200000..0x402FFFFF` | `0x40200000..0x402FFFFF` | `0x40291402` (`SceKblParam` section) |
| `0x510..0x51F` | `0x51000000..0x51FFFFFF` | `0x51000000..0x51FFFFFF` | `pa \| 0x00091402` (NSKBL window) |

`GameosPowerMonitorState` (`stage_pa + 0x8000`) supplies SKBL with:
- `size = 0x68`, `powerModeArgument = 0`, `resumeInformation = stage_pa + 0x8100`, `resumeEntry = stage_pa` (ARM mode, bit 0 clear).
- `cp15[0]` (`SCTLR`) = `0x20C5587D` (`M|C|Z|I|RR|AFE`), `cp15[2]` (`CPACR`) = `0x00F00000`, `cp15[3..4]` (`TTBR0`/`TTBR1`) = `(stage_pa + 0x4000) | 0x42`, `cp15[5]` (`TTBCR`) = `0`, `cp15[6]` (`DACR`) = `0x55555555`, `cp15[10]` (`CONTEXTIDR`) = `0xF7`.

### 2.3 KBL Parameter Sanitization & Scratchpad Hook

`stage_kbl_param()` copies the live 0x200-byte `SceKblParam` from `sceKernelSysrootGetKblParam()` and applies five field writes so NSKBL executes a cold-boot initialization sequence:

| Offset | Field | Value |
| --- | --- | --- |
| `+0x6C` | `boot_type_indicator_1` | `orig & ~0x00020000` (clears `BOOT_TYPE_RESUME`) |
| `+0xC0` | `poweroff_factor` | `0` |
| `+0xC4` | `wakeup_factor` | `4` (normal power-on) |
| `+0xD0` | `suspendinfo_adr` | `0` |
| `+0xFC` | `magic` | `0xCBAC03AA` |

After `sceKernelDcacheCleanInvalidateRange(stage_va, 0x100000)` and `dsb sy`, the loader arms its `taiHEN` export hook on `SceSysconForDriver_E26488B9` (Syscon scratchpad write) and invokes `ScePowerForDriver_2875994B()` (soft reset request). When `ScePower` writes a non-zero 4-byte address to scratchpad offset `0x0C`, the hook substitutes `stage_pa + 0x8000`.

### 2.4 Four-Core ARMv7 Trampoline

SKBL enters `boot/trampoline/trampoline.S` (`_start`) on all four Cortex-A9 cores at `VA == PA == stage_pa`:

1. Each core executes `cpsid aif, #0x13`, `clrex`, writes `SCTLR = 0`, executes `ICIALLU`, `BPIALL`, and `TLBIALL`, reads `cpu = MPIDR & 3`, stores `hdr->arrived[cpu] = 1`, and signals `dsb sy; sev`.
2. Cores 1–3 wait in `wfe` until `hdr->go_flag != 0`.
3. Core 0 waits in `wfe` until `arrived[1] & arrived[2] & arrived[3] == 1`, then copies words in flat physical space:
   - `stage_pa + 0x08400` → `0x40200100` (`0x200` bytes)
   - `stage_pa + 0x10000` → `0x51000000` (`hdr->nsbl_size` bytes)
   - `stage_pa + 0x40000` → `0x51200000` (`hdr->bundle_size` bytes)
4. Core 0 executes `dsb sy`, invalidates `ICIALLU` and `BPIALL`, sets `hdr->go_flag = 1`, executes `dsb sy; sev`, and all four cores invalidate `ICIALLU`/`BPIALL` and execute `bx 0x51000000`.

### 2.5 NSKBL Hooks & RAM Overlay

`boot_bundle.bin` is placed at physical `0x51200000`, above NSKBL `_end` (`0x511C789C`) within NSKBL's 16 MiB 1:1 RWX window (`0x51000000..0x51FFFFFF`). `nsbl_hooks.c` is compiled per firmware target (`nsbl_hooks_360.bin` / `nsbl_hooks_365.bin`) with firmware-specific `KblReadSectors` (`0x5101C5C8` on 3.60, `0x5101C7D0` on 3.65), `io_open` displaced `movw r4` literal (`0x637C` on 3.60, `0x64F4` on 3.65), and authentication continuation targets (`-0x13C` on 3.60):

| Physical Range | Contents |
| --- | --- |
| `0x51200000..0x5120001F` | 8-entry Thumb-2 `b.w` vector table (`hooks_vector_table`) |
| `0x51200020..0x51203FFF` | `nsbl_hooks.bin` (`.text`, `.rodata`, `.data`, `.bss`, padded to 16 KiB) |
| `0x51204000..0x512042BF` | `GameosOverlayTable` (`magic = 0x534F4D47`, `count`, 12 × `{char path[48], u32 offset, u32 size}`) |
| `0x512042C0..` | 64-byte-aligned fSELF images (`SceSysmem`, `SceSblACMgr`, `SceSdif`, `SceSdstor`, `SceIofilemgr`, `SceSblAuthMgr`, `SceSysStateMgr`, `SceProcessmgr`, `SceKernelModulemgr`) |

| Vector Offset | NSKBL Hook Site | Handler & Behavior |
| --- | --- | --- |
| `+0x00` | `0x510010EE` | `hook_mmc_read_sector`: wraps `0x5101C7D0` (`KblReadSectors`). On `sector == 0`, checks sector 1 for `"Sony Computer En"` (`0x796E6F53`, `0x6D6F4320`, `0x65747570`, `0x6E452072`) and copies 512 bytes over sector 0. |
| `+0x04` | `0x510017D4` | `hook_io_open`: searches `GameosOverlayTable`; on hit, sets `*(u32 *)0x510B051C = 4` and returns `0x4001`. On miss, replays displaced prologue and branches to `0x510017DA`. |
| `+0x08` | `0x510018A8` | `hook_io_lseek`: if `*(u32 *)0x510B051C == 4`, services seek (`SET`/`CUR`/`END`); else replays prologue and branches to `0x510018AE`. |
| `+0x0C` | `0x510018E0` | `hook_io_read`: if `*(u32 *)0x510B051C == 4`, copies from overlay buffer; else replays prologue and branches to `0x510018E6`. |
| `+0x10` | `0x51001900` | `hook_io_close`: if `*(u32 *)0x510B051C == 4`, resets overlay state and clears `0x510B051C`; else replays prologue and branches to `0x51001906`. |
| `+0x14` | `0x51016EA4` | `hook_auth_header`: on `handle == 1`, `"SCE\0"` magic, and `hdr[8] & 0x80`, records `segmentInfo[i].compression` (`1` plain / `2` zlib), populates `SelfAuthRequest.module` (`auth + 0x98`, `0x90` bytes) with `programAuthorityId` and kernel capability/attribute templates, and returns `0`. Signed SELFs fall through to `0x51016EAA`. |
| `+0x18` | `0x51016F94` | `hook_setup_segment`: returns cached compression type when `g_fself_active != 0`; else falls through to `0x51016F98`. |
| `+0x1C` | `0x51016FD0` | `hook_auth_segment`: returns active segment compression type (`1` = raw memcpy, `2` = zlib in `SelfDecrypterLoadSegment`) when `g_fself_active != 0`; else falls through to `0x51016FD6`. |

During kernel handoff, `SceSysStateMgr` executes `sceKernelAddressSpaceUnmap(SCE_KERNEL_ADDRESS_SPACE_ID, 0xf7, 0xc, (void *)0x51000000, 0x1000000)`, releasing the entire `0x51000000..0x51FFFFFF` physical range to `ScePhyMemPartGame`.

---

## 3. Memory Architecture

### 3.1 Physical Memory Map

Retail PSP2 (`3.650.011-CEX`) hardware contains 512 MiB LPDDR2 (`0x40000000..0x5FFFFFFF`, tracked in 1 MiB units by `PhyMemLowMain`) and 128 MiB CDRAM (`0x20000000..0x27FFFFFF`, tracked in 256 KiB units by `PhyMemLowStatic`).

GameOS defines four boot profiles (`GameosProfile` `0..3`), combining two independent axes: `ScePhyMemPartPhyCont` size (`1 MiB` vs `26 MiB` for Venezia hardware video codecs) and `ScePhyMemPartKD` size (`24 MiB` vs `26 MiB` for `SceNetPs`). All profiles allocate `2 MiB` TrustZone, `2 MiB` Shared, `1 MiB` GameCDialog, `0 MiB` Shell (aliased), and `128 MiB` linear CDRAM (`ScePhyMemPartGameCdram`, Shell CDRAM aliased), assigning the entire remaining LPDDR2 range up to `0x60000000` to `ScePhyMemPartGame`.

#### Profile Partition Matrix

| Profile | `NSKBL` Image | Boot Bundle | Boot Config | `KD` | `PhyCont` | `ScePhyMemPartGame` | `CDRAM` |
| --- | --- | --- | --- | ---: | ---: | --- | ---: |
| `GAMEOS_PROFILE_DEFAULT` (`0`) | `nsbl.bin` | `boot_bundle.bin` | `psp2config.txt` | 24 MiB | 1 MiB | **482 MiB** (`0x41E00000..0x5FFFFFFF`) | 128 MiB |
| `GAMEOS_PROFILE_VENEZIA` (`1`) | `nsbl.bin` | `boot_bundle_venezia.bin` | `psp2config.txt` | 24 MiB | 26 MiB | **457 MiB** (`0x43700000..0x5FFFFFFF`) | 128 MiB |
| `GAMEOS_PROFILE_NETWORK` (`2`) | `nsbl_net.bin` | `boot_bundle_net.bin` | `psp2cfg_n.txt` | 26 MiB | 1 MiB | **480 MiB** (`0x42000000..0x5FFFFFFF`) | 128 MiB |
| `GAMEOS_PROFILE_VENEZIA_NETWORK` (`3`) | `nsbl_net.bin` | `boot_bundle_venezia_net.bin` | `psp2cfg_n.txt` | 26 MiB | 26 MiB | **455 MiB** (`0x43900000..0x5FFFFFFF`) | 128 MiB |

#### Default Profile Comparison

| Partition / Region | Stock 3.650.011-CEX Range (`vita` / `dolce`) | Stock Size | GameOS Default Range | Default Size | Delta |
| --- | --- | ---: | --- | ---: | ---: |
| TrustZone / Secure World | `0x40000000..0x401FFFFF` | 2 MiB | `0x40000000..0x401FFFFF` | 2 MiB | `0` |
| `ScePhyMemPartKD` | `0x40200000..0x425FFFFF` / `..0x421FFFFF` | 36 / 32 MiB | `0x40200000..0x419FFFFF` | 24 MiB | `-12 / -8 MiB` |
| `ScePhyMemPartPhyCont` | `0x42600000..0x43FFFFFF` / `0x42200000..0x43BFFFFF` | 26 MiB | `0x41A00000..0x41AFFFFF` | 1 MiB | `-25 MiB` |
| `ScePhyMemPartShared` | `0x44000000..0x447FFFFF` / `0x43C00000..0x443FFFFF` | 8 MiB | `0x41B00000..0x41CFFFFF` | 2 MiB | `-6 MiB` |
| `ScePhyMemPartGameCDialog` | `0x44800000..0x450FFFFF` / `0x44400000..0x44CFFFFF` | 9 MiB | `0x41D00000..0x41DFFFFF` | 1 MiB | `-8 MiB` |
| `ScePhyMemPartShell` | `0x45100000..0x482FFFFF` / `0x44D00000..0x482FFFFF` | 50 / 54 MiB | *(aliased → CDialog)* | 0 MiB | `-50 / -54 MiB` |
| `PhyMemLowMain` (unallocated pool) | `0x48300000..0x4FFFFFFF` | 125 MiB | *(exhausted)* | 0 MiB | `-125 MiB` |
| `ScePhyMemPartGame` | `0x50000000..0x5FFFFFFF` | 256 MiB base | `0x41E00000..0x5FFFFFFF` | 482 MiB | `+226 MiB` |
| **LPDDR2 Total** | `0x40000000..0x5FFFFFFF` | **512 MiB** | `0x40000000..0x5FFFFFFF` | **512 MiB** | **`0`** |
| `ScePhyMemPartGameCdram` | `0x20000000..0x26FFFFFF` | 112 MiB | `0x20000000..0x27FFFFFF` | 128 MiB | `+16 MiB` |
| `ScePhyMemPartShellCdram` | `0x27000000..0x27FFFFFF` | 16 MiB | *(aliased → GameCdram)* | 0 MiB | `-16 MiB` |
| **CDRAM Total** | `0x20000000..0x27FFFFFF` | **128 MiB** | `0x20000000..0x27FFFFFF` | **128 MiB** | **`0`** |

#### PhyMemLowMain Dynamic Pool

`NSKBL` (`PhyMemLowStart()`) initializes `PhyMemLowMain` (`s_phyMemLowMain`, memory type `0x10001`) as a 1 MiB-unit bitmap covering `0x40000000..0x5FFFFFFF`, reserves `0x40000000..0x401FFFFF` (2 MiB) via `PhyMemLowAlloc()`, and allocates `ScePhyMemPartKD` sequentially at `0x40200000`. `SceProcessmgr` (`CreateDefaultBudget()`) marks the remaining fixed LPDDR2 partitions occupied via `PhyMemLowMainMarkUsed()`.

On stock `3.650.011-CEX` (`vita` and `dolce` identically, as `ScePhyMemPartKD + ScePhyMemPartShell = 86 MiB` on both), `0x48300000..0x4FFFFFFF` (`125 MiB`, `0x07D00000`) remains free in `PhyMemLowMain` after boot and serves two dynamic consumers:
- **Mini-application budgets:** `sceKernelCreateBudget()` invokes `sceKernelCreatePhyMemPart()` (`pbase == 0`), carving segments from `PhyMemLowMain` via `PhyMemLowMainAlloc()` (with multi-segment chain fallback on fragmentation).
- **Game memory expansion:** `appmgrProcessCreateGame()` expands `ScePhyMemPartGame` beyond its 256 MiB base by `+29 MiB`, `+77 MiB`, or `+109 MiB` (`param.sfo` `ATTRIBUTE2` modes `1`–`3`, reaching up to 365 MiB total) via `sceKernelGrowBudget(2, 0, memorySize << 20)` → `sceKernelGrowPhyMemPart()`, and games may request runtime growth via `sceAppMgrGrowMemory()` / `sceAppMgrGrowMemory3()`.

GameOS commits all 512 MiB of `PhyMemLowMain` statically at boot, absorbing the 125 MiB dynamic pool and reclaimed fixed partitions into a single contiguous `ScePhyMemPartGame` segment (`482 / 457 / 480 / 455 MiB` depending on profile). Because `PhyMemLowMain` holds 0 MiB free, `SceAppMgr` is patched at `0x81001EEE` to bypass `sceKernelGrowBudget()`, avoiding `SCE_KERNEL_ERROR_CANNOT_GROW_PHYMEMPART` in `appmgrProcessCreateGame()`.

#### KD Partition

Three `mov.w fp` immediates in `NSKBL` (`0x5100D036`, `0x5100D1BE`, `0x5100D1C2`) are patched from `0x2400000`/`0x2000000` to `0x1800000` (24 MiB, `nsbl.bin`) or `0x1A00000` (26 MiB, `nsbl_net.bin`). Non-networking profiles fit within 24 MiB through three reductions:
- `ConfReader_mountDefaultBootimage()` is bypassed at `SceSysStateMgr` `0x8100007A` (-3.04 MiB boot peak).
- `SceSysstatemgrReserved` is reduced from `0x180000` to `0x1000` at `SceSysStateMgr` `0x810000F2` (-1.5 MiB).
- `config/psp2config.txt` loads 25 individual drivers from `ur0:gameos/kd/` instead of ~65 stock modules.

Networking profiles add `+2 MiB` to `ScePhyMemPartKD` (`26 MiB`) to accommodate `SceNetPs` kernel mbuf pools and BSD TCP/IP state tables without reducing runtime KD headroom.

#### Shell Partition Aliasing

`CreateDefaultBudget()` in `SceProcessmgr` initializes three fixed system budgets: `SceProcessmgrKernelBudget`, `SceProcessmgrShellBudget`, and `SceProcessmgrFullGameBudget` (resolved dynamically at runtime across UIDs `0x10040..0x1009F` by partition signature; `0x10059` / `0x1005B` / `0x1005D` on 3.65-CEX). Because kernel callers dereference `g_shellPart` and `g_shellCdramPart` as valid `PhyMemPart` objects:
- `cave_alias_shell` (`processmgr_cave.S +0x04`, invoked from `0x810081D8` on 3.65 / `0x810082BC` on 3.60) assigns `g_shellPart = g_gameCDialogPart` (`seg1` `[r7] = [r7 + 0x24]` on 3.65; `[r7] = [r7 + 0x20]` on 3.60, parameterized via `GAME_CDIALOG_PART_OFF`).
- `0x8100826E` (3.65) / `0x81008352` (3.60) skips `CreateDefaultPhyMemPart("ScePhyMemPartShellCdram", ...)`, `0x810082A2` / `0x81008386` extends `ScePhyMemPartGameCdram` to `0x8000000` (128 MiB), and `cave_alias_cdram` (`processmgr_cave.S +0x00`, invoked from `0x810082AE` / `0x81008392`) assigns `g_shellCdramPart = g_gameCdramPart`.

### 3.2 Linear CDRAM Mapping

Stock `SceSysmem` applies a 16 MiB cyclic rotation across CDRAM virtual-to-physical translation (`MemBlockCdramPbase`, `MemBlockCdramPhyToVir`, `MemBlockCdramVirToPhy`):

| Path | Stock 3.650.011-CEX Translation | GameOS Translation |
| --- | --- | --- |
| User `PA → VA` | `pa < 0x27000000 ? pa + 0x41000000 : pa + 0x39000000` | `pa + 0x40000000` |
| User `VA → PA` | `va >= 0x61000000 ? va - 0x41000000 : va - 0x39000000` | `va - 0x40000000` |
| Kernel `PA → VA` | `pa < 0x27000000 ? pa + 0x01000000 : pa - 0x07000000` | `pa` (identity) |
| Kernel `VA → PA` | `va >= 0x21000000 ? va - 0x01000000 : va + 0x07000000` | `va` (identity) |

Under the stock rotation, a contiguous physical allocation crossing `PA 0x26FFFFFF → 0x27000000` wraps discontinuously in user VA from `0x67FFFFFF → 0x60000000`. Patching all six sites in `SceSysmem` (`0x8100A806`, `0x8100A816`, `0x8100B904`, `0x8100BAFC`, `0x8100BB90`, `0x8100BBE6`) establishes a flat linear mapping over `PA 0x20000000..0x27FFFFFF` ↔ `VA_user 0x60000000..0x67FFFFFF` / `VA_kern 0x20000000..0x27FFFFFF`.

### 3.3 User Virtual Address Spaces & SGX543 MMU

| Address Space | Stock Virtual Range (Size) | GameOS Virtual Range (Size) | Backing Memblock Type |
| --- | --- | --- | --- |
| `SceKernelUserCdram` | `0x60000000..0x67FFFFFF` (128 MiB) | `0x60000000..0x67FFFFFF` (128 MiB) | `SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW` |
| `SceKernelUserUncache` | `0x70000000..0x7FFFFFFF` (256 MiB) | `0x69000000..0x7FFFFFFF` (368 MiB) | `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE` |
| `SceKernelUserCDialogNC` | `0x68000000..0x6FFFFFFF` (128 MiB) | `0x68000000..0x68FFFFFF` (16 MiB) | `SCE_KERNEL_MEMBLOCK_TYPE_USER_CDIALOG_NC_RW` |
| `SceKernelUserMain` | `0x81000000..0xCFFFFFFF` (1,264 MiB) | `0x81000000..0xCFFFFFFF` (1,264 MiB) | `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW` |

`SceSysmem` `s_userPartitions[]` (`0x810289C0`) is patched in GameOS to reclaim the upper 112 MiB of the unused `SceKernelUserCDialogNC` window into `SceKernelUserUncache` (`0x69000000..0x7FFFFFFF`, 16 MiB-aligned per `TinyPartitionInitRaw`), expanding uncached direct-to-LPDDR2 GPU virtual address space from 256 MiB to **368 MiB** as a strict superset of its stock range while retaining 16 MiB for `SceKernelUserCDialogNC` at its original base (`0x68000000..0x68FFFFFF`). The combined `[0x68000000, 0x80000000)` span remains identically aligned with `SceGpuEs4` Heap 20 (`0x07000014`, 384 MiB uncached) and every OS uncached-VA classification (`(va - 0x60000000) < 0x21000000` in `SceSysmem`, `SceDmacMgr`, `SceSblDmac5Mgr`, `SceAudio`, and `SceVenezia`).

`SceGpuEs4` sizes its SGX543 MMU page-table pools during driver initialization from the active physical partitions configured by `SceProcessmgr`, allowing `sceGxmMapMemory()` across the full 368 MiB uncached `USER_RW_UNCACHE` window (direct `SSX_MainXB_TA_LPDDR0`, PTE `0x000`), the full profile cached `USER_RW` partition (up to 482 MiB, ACP-coherent `SSX_MainXB_TA_ACP`, PTE `0x7E0`), and the entire 128 MiB linear CDRAM partition.

### 3.4 ARMv7 16 MiB Supersections & SGX543 Variable Pages

Stock `SceSysmem` (`L1PageTableMap()` / `sceKernelMMUMapSupersections()`) and `SceGpuEs4` (`sceGpuMmuSelectPageTableSize()`) implement hardware support for ARMv7 16 MiB Supersections (`MMU_L1_SUPERSECTION`, `domain == 0`) and SGX543 4 MiB variable GPU pages (`pageShift = 22`, PDE flags `0xB`, `entryCount = 1`, 16-byte page table per 4 MiB PDE instead of 1,024 × 4 KiB PTEs / 4 KiB page table), contingent on simultaneous VA and PA alignment at 16 MiB and 4 MiB boundaries. On stock firmware, `PartitionAllocMemBlockCoreByCommandRaw()` clamps default VA alignment to `1 MiB`, `PhyMemPartAllocPhyPage1MCoreAssertRaw2()` allocates at `1 MiB` alignment from the non-16 MiB-aligned low end (`0x41E00000` / `0x43700000`), 1 MiB buddy refills carve from the high end (`0x13`), and `PhyMemPartCdramAlloc()` requests `align = 0`.

GameOS appends `tools/caves/sysmem_cave.S` (`0x8102F280`, 654 B in `SceSysmem` segment-0 slack) and patches four sites in `SceSysmem` with transparent `16 MiB → 4 MiB → 1 MiB` fallback:

| Mechanism | Site(s) | Behavior |
| --- | --- | --- |
| VA alignment promotion (`cave_va_alloc`) | `0x8100BB12` | Wraps `PartitionAllocMemBlockInListByCommandRaw()`. For `domain == 0` (`[part + 0x50] == 0`) allocations lacking `ATTR_HAS_ALIGNMENT` (`0x4`) and `ATTR_NO_ALIGN` (`0x100000`), attempts `16 MiB` (`size >= 16 MiB`), then `4 MiB` (`size >= 4 MiB`), then `orig_align`. |
| Physical alignment & top-down carving (`cave_phy_alloc`) | `0x8100E0F4`, `0x8100E0A6` | Switches 1 MiB buddy refills (`0x8100E0A6`: `0x13 → 0x11`) to allocate from the low end upward, keeping the 512 MiB-aligned physical top (`0x60000000` downward) intact. For exact 1 MiB-multiple requests `>= 4 MiB` with `(flags & 0x30) != 0x20`, walks `PhyMemPart->freeList` high-to-low for a `16 MiB`-aligned (`size >= 16 MiB`) or `4 MiB`-aligned contiguous run, handles exact/top/bottom/interior 3-way splits, and falls back to stock `PhyMemPartAllocPhyPage1MCoreAssertRaw2()` under fragmentation. |
| CDRAM alignment promotion (`cave_cdram_alloc`) | `0x8100B8C2` | Wraps `PhyMemPartCdramAlloc()`. When `align == 0` and `size >= 4 MiB`, attempts `PhyMemLowAlloc` at `16 MiB` (`size >= 16 MiB`), then `4 MiB`, then `0`, aligning both physical CDRAM and linear user VA (`PA + 0x40000000`). |

No `SceGpuEs4` binary patches are required: once `SceSysmem` delivers 4 MiB / 16 MiB aligned VA and PA blocks across `USER_RW`, `USER_RW_UNCACHE`, and `USER_CDRAM_RW`, `SceSysmem` emits 16 MiB ARMv7 Supersection L1 descriptors (`PAR[1] == 1`) and `SceGpuEs4` promotes mapped 4 MiB GPU PDEs to `pageShift = 22` automatically.

---

## 4. Binary Patcher

### 4.1 Build-Time Verification & Cave Injection

`tools/patch_365.py` accepts `FW_VER=360|365`, resolves both `agent/fw` (`elf/os0/kd/`, `slb2/dec/`) and `sceutils` (`fs_dec/os0/kd/`, `bootimage/`, `SLB2_dec/`) firmware dump layouts, transforms unmodified stock ELFs from `$FW_DIR`, and packs uncompressed fSELFs via `mkfself.py --like <stock.skprx|stock.suprx> --no-compress` into `build/patched_360/` and `build/patched_365/`:
1. **Byte verification (`patch_bytes_checked`):** Compares every target slice against expected firmware bytes before overwriting.
2. **Relocation collision check (`decode_sce_reloc_offsets` / `check_no_reloc_overlap`):** Decodes all compressed `PT_SCE_RELA` (`p_type == 0x60000000`, forms `0..9`) records and asserts zero overlap between patched ranges and any 4-byte relocation entry in segment 0.
3. **Segment-0 cave appending (`append_seg0_cave`):** Links position-independent Thumb-2 caves (`sysmem_cave.S`, `authmgr_cave.S`, `sdif_cave.S`, `sdstor_notify_cave.S`, `processmgr_cave.S`, `power_cave.S`, `appmgr_resume_cave.S`, `net_ps_cave.S`, `sysmodule_net_cave.S`, `libnetctl_cave.S`) into the virtual alignment gap between `PT_LOAD[0]` end and `PT_LOAD[1]` start, updates `PT_LOAD[0]` `p_filesz`/`p_memsz`, and shifts subsequent program header file offsets by 64-byte-aligned deltas.
4. **Relocation injection (`append_sce_relocs_form0`):** Appends 12-byte `form=0` `R_ARM_ABS32` (`type1 = 2`) records to `PT_SCE_RELA`, adjusts subsequent segment file offsets, and re-decodes the full `PT_SCE_RELA` stream to verify ASLR pointers embedded inside caves (used for `SceLibNetCtl`).

`tools/check_nids_365.py` parses `SceModuleExports` from both 3.60-CEX and 3.65-CEX kernel ELFs and audits every `(libnid, nid)` import in all firmware-targeted kernel binaries (`stubs_360`/`stubs_365`, `supervisor_360`/`supervisor_365`) and universal binaries (`gameos_loader.skprx`, `net_ps_stub.skprx`).

### 4.2 Patch Table (`3.650.011-CEX` Reference)

| Module | Address(es) | Modification |
| --- | --- | --- |
| `NSKBL` (`nsbl.bin`, `nsbl_net.bin`) | `0x510010EE`, `0x510017D4`, `0x510018A8`, `0x510018E0`, `0x51001900`, `0x51016EA4`, `0x51016F94`, `0x51016FD0` | `bl`/`b.w` hooks into `nsbl_hooks.bin` vector table at `0x51200000`. |
| `NSKBL` (`nsbl.bin`, `nsbl_net.bin`) | `0x5100D036`, `0x5100D1BE`, `0x5100D1C2` | `mov.w fp, #0x1800000` (24 MiB KD in `nsbl.bin`) or `#0x1A00000` (26 MiB KD in `nsbl_net.bin`). |
| `SceSysmem` | `0x8100A806`, `0x8100A816`, `0x8100B8C2`, `0x8100B904`, `0x8100BAFC`, `0x8100BB12`, `0x8100BB90`, `0x8100BBE6`, `0x8100E0A6`, `0x8100E0F4`, `0x81028A48`, `0x81028A8C` + cave `0x8102F280` (`sysmem_cave.S`) | Linear CDRAM VA↔PA bijection (`±0x40000000` user, identity kernel); `s_userPartitions[]` expansion of `SceKernelUserUncache` to `0x69000000..0x7FFFFFFF` (368 MiB) by shrinking `SceKernelUserCDialogNC` in place to `0x68000000..0x68FFFFFF` (16 MiB, 16 MiB-aligned for `TinyPartitionInitRaw`) inside SGX543 Heap 20 (`0x68000000..0x7FFFFFFF`); low-end 1 MiB buddy refills (`0x8100E0A6`: `0x13 → 0x11`) and `sysmem_cave.S` (`cave_va_alloc`, `cave_phy_alloc`, `cave_cdram_alloc`) promoting `>= 4 MiB` / `>= 16 MiB` `domain == 0` and CDRAM allocations to 4 MiB / 16 MiB VA+PA alignment for ARMv7 16 MiB Supersections and SGX543 4 MiB variable GPU pages with 1 MiB fallback. |
| `SceSblACMgr` | `0x8100284C`..`0x81002853` | Sets `fatfsUserPermissions[6..7]` from `{0x0, 0x0}` to `{0x1, 0x1}` (`VFS_AC_MODE_READ`), permitting `0x10`/`0x20` user threads to stat, read, and load system-attribute FAT files (such as `ur0:data/libshacccg.suprx`) while preserving write denial. |
| `SceSdif` | `0x81003E7C` + cave `0x8100BCE0` (`sdif_cave.S`) | Hooks `sceMmcReadSector`. When `part->contextGlobal->port.index == 0` (`+0x2420`) and `sector == 0`, reads/copies Enso's real SCE MBR from sector 1 if `"Sony Computer En"` matches; falls back to sector 0 otherwise. |
| `SceSdstor` | `0x810012FC`, `0x8100249E`, `0x81002946`, `0x810041E2`, `0x81004A24`, `0x81004B76` + cave `0x81006D40` (`sdstor_notify_cave.S`) | NOPs branches gated on `SceSysrootForDriver_55392965()` / `SceSysrootForDriver_F804F761()` so GameCard port 1 initializes standard SD/SDHC/SDXC media (SD2Vita) via `SceSdifForDriver_C1271539`. Redirects port-1 suspend (`0x81004A24 → 0x8100492E`) and resume (`0x81004B76 → 0x81004936`) into native `sdintr_suspend_usd` / `sdintr_resume_usd`, and hooks `sdintr_resume_usd` (`0x810041E2`) through `sdstor_notify_cave.S` to invoke `vfsNotifyDeviceStatus(0x800)` when either the Sony Memory Card (`port == mcPort`) or a present SD2Vita (`port == 1 && r9 == 0`) resumes. |
| `SceIofilemgr` | `0x810002A0` | Replaces `ble.n` (`0xDD02`) with `b.n 0x810002A8` (`0xE002`) in `IofilemgrModuleProcSuspend`, bypassing `vfs_process_suspend()` so open user file descriptors survive hardware suspend/resume natively without external plugins. |
| `SceSblAuthMgr` | `0x810007E8`, `0x81000854`, `0x81000972`, `0x810009CC` + cave `0x81001910` (`authmgr_cave.S`) | Kernel and user fSELF bypass plus signed-SELF partition retry. Stores `is_fself` (`[area + 0x190]`) and `seg_comp[8]` (`[area + 0x194]`) in `AuthMgrPacketArea.reserved`. Maps safe-homebrew `authId` `0x2F00000000000002` → `0x2F00000000000001` with Game capability (`0x20`); grants `PERMISSION_SYSTEM` (`0x40`) to `0x280xxxxx` authIds so `sceKernelSysrootGetThreadAccessLevel()` matches `SceSblACMgr` FAT/PFS rules. At `0x81000854`, wraps `authMgrSendPacketCore` (`cave_auth_send`): when F00D returns `SCE_SBL_ERROR_AC_MODULE_TYPE` (`0x800F0B32`) for a signed user SELF loaded from a non-canonical partition (e.g. `ur0:data/libshacccg.suprx`, `mediaType = 0x6`), rebuilds the packet and retries `mediaType` `0x03` (`vs0:`), `0x17` (`ux0:app`), `0x18` (`ux0:patch`), and `0x0C` (`ux0:`). |
| `SceSysStateMgr` | `0x8100007A`, `0x810000F2`, `0x81000D70`, `0x81000D9A`, `0x81000E2C`, `0x810023C0`, `0x810023DB` | Bypasses `SceKernelBootimage` (`os0:kd/bootimage.skprx`) mount; sets `SceSysstatemgrReserved = 0x1000`; sets config open retry count to 30 on any error (waiting for `ur0:` mount); bypasses QAF check for plaintext config; rewrites `vita`/`dolce` config paths to `ur0:gameos/psp2config.txt` (default/Venezia) or `ur0:gameos/psp2cfg_n.txt` (Networking profiles). |
| `SceProcessmgr` | `0x8100812C`..`0x810082AE` + cave `0x8100C190` (`processmgr_cave.S`) | Emits four profile variants (`1M`/`26M` PhyCont × `24M`/`26M` KD → `482M`/`457M`/`480M`/`455M` Game Main), `2M` Shared, `1M` CDialog, `0M` aliased Shell, and `128M` GameCdram (`0x20000000`) with aliased ShellCdram. |
| `ScePower` | `0x810030A2`, `0x810030A8`, `0x810030EE`, `0x81003136`, `0x81003AF6`, `0x81003B04`, `0x8100404E`, `0x8100407A`..`0x8100408C`, `0x81004C16`, `0x81004CD8`, `0x81005098`, `0x81005146`, `0x81005576`, `0x810098E9` + cave `0x8100A9A0` (`power_cave.S`) | Locks hardware clocks at **ARM 500 (494) MHz, BUS 222 MHz, GPU 222 MHz, GPU XBAR 166 MHz** from boot and across process creation and resume. Sets `voltageIndex[9] = 1` (factory-fused 444 MHz ARM voltage rail); extends `scePowerSetArmClockFrequency` selector ladder via `power_cave.S` to selector `9` (500 MHz); disables auto-clock-down for `>= 444 MHz`; raises user ARM cap to 500 MHz and bypasses the 166 MHz non-privileged GPU cap; sets `gpuLimitOverride = 1` (disables brightness/WLAN GPU throttling); skips `powerBeginKernelClockReduction()` at `0x81004C16` so the kernel process node preserves the max-OC floor; updates default per-process clock literal pools at `0x81004CD8` to `(222, 500, 166, 222)`. |
| `SceAVConfig` | `0x81001994`, `0x81001F80`, `0x81002018`, `0x8100212A`, `0x8100215C` | Replaces `blx 0x8100311C` (`sceSblACMgrIsSystemProgram(0)`) with `movs r0, #1; nop` in `sceAVConfigSetDisplayBrightness`, `sceAVConfigSetSystemVol`, `sceAVConfigWriteRegSystemVol`, `sceAVConfigMuteOn`, and `sceAVConfigDisplayOn`. |
| `SceAppMgr` | `0x810012D8`, `0x810013CE`, `0x8100A2DE` | Replaces `SceSysrootForDriver_421EFC96` calls with `movs r0, #0; nop` (avoids `ENOTSUP` / `0x80010030` panic on CEX without `SceDeci4pSDbgp` under `launchOrigin == 2`). |
| `SceAppMgr` | `0x81001EEE` | Unconditional branch to `0x81001F04` in `appmgrProcessCreateGame`, skipping `sceKernelGrowBudget(2, 0, memorySize << 20)` because `PhyMemLowMain` is exhausted and `ScePhyMemPartGame` already holds the full profile allocation. |
| `SceAppMgr` | `0x8101828C`..`0x810182DF` | Replaces the rigid `[A-Z]{4}[0-9]{5}` check in `appmgrIsValidTitleId()` with an 84-byte inline loop accepting any 9-character `[0-9A-Za-z_-]` NUL-terminated homebrew Title ID (resolving `SCE_APPMGR_ERROR_INVALID_PARAM_SFO = 0x80800015` on titles such as `VITASHELL`), while preserving the `NPXS1` system-title check at `0x810182E0`. |
| `SceAppMgr` | `0x8101F438` | NOPs `APPMGR_ERROR_NON_PFS_UX0` rejection in `appmgrMountProcessContent` for unencrypted homebrew ELFs on `ux0:`. |
| `SceAppMgr` | `0x8100A87C` + cave `0x8104EE50` (`appmgr_resume_cave.S`) | Redirects `bl updateActiveAppState` in `_sceAppMgrSystemResume` through `appmgr_resume_cave.S` to lock `g_appmgrMainMutex`, invoke `_deviceSetAudioPortsDisabled(0)`, unlock the mutex, invoke `_deviceSetBgmEnabled(1)`, `_sceAppMgrSetPowerSaveModeInternal(0, 0)`, and `_deviceRefreshDisplay()`, and tail-call `updateActiveAppState()`, restoring game audio and display routing without `SceShell`. |
| `SceAppMgr` | `0x8101F7BC` | Skips FIOS2 drive-blacklist overlay installation in `appmgrMountProcessContent`, preserving direct `ux0:data/` I/O. |
| `SceKernelModulemgr` | `0x8100D0A4`, `0x8100D4E4` | Redirects `g_preloadModules[8].path` from `"vs0:sys/external/libshellsvc.suprx"` to `"ur0:gameos/us/libshellsvc.suprx"` and clears `PRELOAD_SHARED` (`0x32 → 0x30`, matching `apputil.suprx`) so every user process preloads the shell-less `SceShellSvc` image directly. |
| `SceShellSvc` | `0x8100EA74`, `0x8100EDD4`, `0x8100EE38`, `0x8100EF10`, `0x8100F010`, `0x8100F11C`, `0x8100F1BE`, `0x8100F26A`, `0x8100F312` | NOPs all 7 `!m_connected → return NULL` branches across `SceShellSvc_B31E7F1C` and the 6 inlined `ShellSvcClient::getClient()` event-flag wrappers so callers (`SceShellUtil`, `ScePromoterUtil`, `SceNotificationUtil`, `SceNpCommerce2`, etc.) receive the valid disconnected `IPMI::ClientImpl` object (`m_sessionId == 0`, returning `IPMI_ERROR_NOT_CONNECTED` / `SCE_KERNEL_ERROR_EVF_COND` / `IPMI_ERROR_TERMINATED`) instead of dereferencing `NULL`. Short-circuits `ShellSvcClient::connect()` at `0x8100F312` to return `SHELL_SVC_ERROR_SERVER_NOT_FOUND` (`0x80100961`) without pipe-open retries or warning spam, and stubs `SceShellUtil_D0DDEDBC` (clipboard length) to return `0` without hitting `__breakpoint(0)`. |
| `SceNetPs` *(Networking profiles)* | `0x81010AC0`, `0x8101B716` + cave `0x8102DED0` (`net_ps_cave.S`) | Hooks the tail of `loopattach()` (`0x81010AC0`), runs `if_alloc_sadl()`, marks `loif->if_flags |= IFF_UP`, and calls `in_control_internal(SIOCAIFADDR, &ifra, loif, sp)` (`0x8101A438`) with `127.0.0.1 / 255.0.0.0`, bringing up `lo0` and its loopback route at kernel boot without `SceShell` or `SceWlanBt`. At `0x8101B716` in `in_pcbbind()`, replaces `bl sceNetPsIsDevelopmentMode` (`0x8102A1B8`) with `b.n 0x8101B72C; nop`, bypassing the CEX `EACCES` rejection on reserved port ranges (`< 1024`, `9293..9308`, `40000..65535`). |
| `SceSysmodule` *(all profiles)* | `0x8100003E`, `0x81002066` + cave `0x81002D80` (`sysmodule_net_cave.S`) | Clears `SYSMODULE_LIB_SHARED` (`0x11 → 0x01`) on `s_libs[SCE_SYSMODULE_NETCTL]` and hooks `sysmoduleLoadLib()`'s path copy (`0x8100003E`) to redirect `"libnetctl.suprx"` to `"ur0:gameos/us/libnetctl.suprx"`. |
| `SceLibNetCtl` *(all profiles)* | 95 `blx` call sites + cave `0x8100C3B0` (`libnetctl_cave.S`) + 2 `PT_SCE_RELA` `form=0` relocs | Redirects all 74 `SceShellSvc_B31E7F1C` calls through `cave_get_svc` (unconditionally returning an ASLR-relocated offline `g_offline_svc` object whose `vtable[5]` dispatches `offline_request`) and stubs all 21 `SceShellSvc` event calls (`1FAB9A1E`, `7CBF442B`, `D943CE15`, `FB03FBC9`) to return `0`. `offline_request` returns `0` for `Init` (`0x20000`), `Term` (`0x20001`), `InetGetState` (`0x2000D` → `DISCONNECTED`), and `AdhocGetState` (`0x2000E` → `DISCONNECTED`), and `SCE_NET_CTL_ERROR_NOT_AVAIL` (`0x8041210A`) for Wi-Fi-dependent commands. |

### 4.3 `3.600.011-CEX` Patch Deltas

Ten patched modules (`SceSdif`, `SceSdstor`, `SceIofilemgr`, `ScePower`, `SceAVConfig`, `SceSysmodule`, `SceShellSvc`, `SceLibNetCtl`) plus `SceExfatfs`, `SceRtc`, `SceGpuEs4`, and `SceSyscon` share identical executable code and patch offsets between `3.600.011-CEX` and `3.650.011-CEX` (differing solely in their 4-byte `SceModuleInfo.fingerprint` and 1-byte SDK version). The remaining eight binaries use per-firmware address tables in `tools/patch_365.py` (`FW_CONFIGS["360"]`):

| Module | `3.60-CEX` Delta |
| --- | --- |
| `NSKBL` | `KblReadSectors` at `0x5101C5C8`; `io_open` displaced literal `0x637C`; authentication hooks at `0x51016D68` / `0x51016E58` / `0x51016E94` (`-0x13C`); KD partition immediates at `0x5100E596` / `0x5100E71E` / `0x5100E722` (`+0x1560`). |
| `SceSysmem` | Cave at `0x8102F380`; `va_fn` `0x8100F6F4`, `phy_fn` `0x81012E5C`, `cdram_fn` `0x81013D30`; CDRAM translation sites `+0x3F88`; buddy refill `0x810131BA`; `s_userPartitions[]` `Uncache`/`CDialogNC` at `0x810289C8`/`0x81028A08` (`-0x80`). |
| `SceSblACMgr` | `fatfsUserPermissions[6..7]` at `0x810027FC..0x81002803` (`-0x50`). |
| `SceSblAuthMgr` | `memset`/`memcpy` ARM import stubs at `0x81000E5C`/`0x81000E6C` (`-0x04`); `setup_seg` hook at identical VA (`0x81000972`) with adjusted branch immediate. |
| `SceSysStateMgr` | Config path strings at `0x810023D8` (`dolce`) and `0x810023F3` (`vita`, `+0x18`). |
| `SceProcessmgr` | Cave at `0x8100C1A0`; budget initialization sites shifted `+0xE4`; `g_gameCDialogPart - g_shellPart = +0x20` (`0x8100EF8C - 0x8100EF6C`, vs `+0x24` on `3.65-CEX`). |
| `SceKernelModulemgr` | `g_preloadModules[8]` path at `0x8100D434` (`-0xB0`), flags at `0x8100CED4` (`-0x1D0`). |
| `SceAppMgr` | `appmgrIsValidTitleId` at `0x81017F90..0x81017FE3`; FIOS2 overlay skip at `0x810230D2 → 0x810230BC`; `appmgr_resume_cave.S` placed at `0x8104EE70` (`+0x20`, same hook site `0x8100A87C`). `APPMGR_ERROR_NON_PFS_UX0` (`0x8080004C`) does not exist in `3.600.011-CEX` (omitted). |
| `SceNetPs` | Cave at `0x8102DB70`; `if_alloc_sadl` `0x8100EA90`, `in_control` `0x8101A0C8`, `loopattach` tail `0x8101076C`, `in_pcbbind` `0x8101B3A6 → 0x8101B3BC`. |
| `SceIofilemgr` *(runtime)* | `seg0` mount-descriptor offsets `0x1D594` (`ux0:` removable), `0x1D740` (`ux0:` internal), `0x1D924` (`uma0:`); post-LOAD VFS cache helpers `clear_ncache` (`0x5A39` vs `0x3A11`) and `invalidate_buff_cache` (`0x126F9` vs `0x106D1`) selected via `GAMEOS_BUILD_FW_360` in `include/gameos_365_api.h` and `kernel/supervisor/savestate.c`. `seg1` vnode pool offsets (`0x24`, `0x19DC`, `0x19E0`) are invariant across both firmwares. |
| `*ForKernel` NIDs | `include/stubs_360.yml` binds `3.600.011-CEX` randomized kernel NIDs (`SceModulemgrForKernel` `0xC445FA63`: `0x97CF7B4E` / `0xD269F915`; `SceSysmemForKernel` `0x63A519E5`: `0x2F6F9C2C` / `0xF4FA0575` / `0x62989905` / `0xEC7D36EF`). All `*ForDriver`, `SceSysrootForKernel` (`0x3691DA45`), and user syscall NIDs are invariant across `3.600.011-CEX` and `3.650.011-CEX`. |

---

## 5. Boot Configuration & Kernel Environment

### 5.1 Driver List

`config/psp2config.txt` (Default and Venezia profiles) loads `gameos_stubs.skprx`, 25 individual drivers unpacked from `SceKernelBootimage` (`os0:kd/bootimage.skprx`) into `ur0:gameos/kd/` (selecting the Conexant `SceCodec` image on `AU_CODEC_IC_CONEXANT` and preserving `SceEnumWakeUp` on `USB_ENUM_WAKEUP`), `kd/net_ps_stub.skprx` (offline `SceNetPsForSyscalls` stub), `kd/sysmodule_net.skprx` (redirecting `SCE_SYSMODULE_NETCTL` to `ur0:gameos/us/libnetctl.suprx`), isolated `taiHEN`, and `gameos.skprx`:

- **Platform:** `SceClockgen`, `SceIdStorage`, `ScePower` (patched for max OC), `SceSblPostSsMgr`, `SceRegistryMgr`, `SceError`
- **Input / Audio:** `SceCtrl`, `SceTouch`, `SceMotionDev`, `SceCodec`, `SceAudio`, `SceHpremote`, `SceAVConfig` (patched), `SceNgs`
- **GPU / Media:** `SceGpuEs4`, `SceGpuEs4Init`, `SceCodecEngineWrapper`, `SceAvcodec`
- **Runtime / VFS:** `SceNpDrm`, `SceUlobjMgr`, `SceFios2Kernel`, `ScePfsMgr`, `SceAppMgr` (patched), `GameosNetPsStub` (Default/Venezia) or `SceNetPs` (Networking), `SceSysmodule` (patched), `SceVshBridge`

`config/psp2cfg_n.txt` (Networking and Venezia + Networking profiles) replaces `kd/net_ps_stub.skprx` with patched `SceNetPs` (`ur0:gameos/kd/net_ps.skprx`).

Omitted modules: `SceShell`, `SceCommonDialog`, `SceNetPs` *(replaced by `GameosNetPsStub` in Default/Venezia; loaded in Networking profiles)*, `SceWlanBt`, `SceBt`, `SceCamera`, `SceAudioin`, `SceHid`, `SceCompat`, `SceCoredump`, `SceGps`, `SceUdcd`/`SceUsbd`/`SceUsb*`.

### 5.2 Static Import Stubs, Coredump Bridge & Runtime Syscalls

`kernel/stubs/gameos_stubs.c` is loaded first in `config/psp2config.txt` and `config/psp2cfg_n.txt`, importing `SceSysrootForDriver` (`0x2ED7F97A`: `0xDD473B05`, `0x400B9793`, `0x9DCD0894`) to install `SceCoredump`'s `SceSysroot` callbacks (`coredumpTrigger`, `coredumpCancel`, and a return-0 `coredumpAddThread`), `SceSysmemForDriver::ksceKernelMemcpyKernelToUser` (`0x6D88EF8A`) for `SceUdcd` output-buffer clearing and syscall struct copy-out, `SceThreadmgrForDriver` (`0x9DCB4B7A` `ksceKernelGetProcessId`), and `SceModulemgrForKernel` (`SceGpuEs4` `seg1` lookup). It exports kernel driver stubs across six omitted driver libraries (resolving static imports of `SceAppMgr`, `SceAVConfig`, and `SceVshBridge`), ten user syscall stub libraries (`208` exact `3.650.011-CEX` NIDs) preventing unlinked `0x00000000` prefetch aborts across omitted hardware drivers and enabling `ScePaf` loading (`SceBt` non-weak import), `GameosStubsForKernel` (`0x474D5354`), and `GameosRuntime` (`0x474D5254`):

| Library | LibNID | Exported Functions | Notes |
| --- | --- | ---: | --- |
| `SceAudioInForDriver` | `0x60928C22` | 6 | Return-0 stubs |
| `SceBtForDriver` | `0xD48CA62D` | 13 | Return-0 stubs |
| `SceCameraForDriver` | `0xBCBC1F4A` | 2 | Return-0 stubs |
| `SceCompatForDriver` | `0x7CFA62CD` | 1 | Return-0 stub |
| `SceCoredumpForDriver` | `0xA351714A` | 16 | `0x097AA37D` and `sceCoredumpTrigger` (`0xA7D214A7`) dispatch to registered `gameos.skprx` handler; remaining 14 return 0 |
| `SceHidForDriver` | `0xB6000991` | 1 | Return-0 stub |
| `SceAudioIn` *(syscall)* | `0xF8DC61A3` | 12 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceBt` *(syscall)* | `0x9785DB68` | 54 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceCamera` *(syscall)* | `0xDA91B3ED` | 46 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceCompat` *(syscall)* | `0x0F35909D` | 34 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceHid` *(syscall)* | `0xE23FAD62` | 28 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceMtpIf` *(syscall)* | `0x5EFA4138` | 15 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceUdcd` *(syscall)* | `0xA84BDE8A` | 8 | `sceUdcdGetDeviceState` (`0xFCD31220`) writes zeroed `SceUdcdDeviceState` with `cable = SCE_UDCD_STATUS_CABLE_DISCONNECTED` (`0x10`) and `sceUdcdGetDeviceInfo` (`0x701C87CF`) zeros 64 bytes before returning `ENODEV`; remaining 6 return `ENODEV` |
| `SceUsbServ` *(syscall)* | `0xDA3C0EF0` | 2 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceUsbstorVStor` *(syscall)* | `0x17F294B9` | 4 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `SceWlan` *(syscall)* | `0x22821EA3` | 5 | Return `SCE_ERROR_ERRNO_ENODEV` (`0x80010013`) |
| `GameosStubsForKernel` | `0x474D5354` | 1 | `gameosStubsRegisterCrashHandler` (`0x1A2B3C4D`) |
| `GameosRuntime` *(syscall)* | `0x474D5254` | 2 | `gameosRuntimeGetVersion` (`0x474D5201`, returns `GAMEOS_RUNTIME_VERSION` `0x00010000`) and `gameosRuntimeInspectMapping` (`0x474D5202`, translates a caller VA via IRQ-masked `DACR_ALL_CLIENT` `ATS1CUR → PAR` and reads the caller's live `SceGpuEs4` `processMemoryContexts` PDE/`GpuPageTable` `pageShift` and `entryCount`) |

On non-networking profiles (`config/psp2config.txt`), `kernel/net_ps_stub/net_ps_stub.c` (`GameosNetPsStub`, `ur0:gameos/kd/net_ps_stub.skprx`) additionally exports `SceNetPsForSyscalls` (`0x2CBED2C6`, 34 syscalls) returning `-50` (`-SCE_NET_ENETDOWN`). `SceNet` (`libnet.suprx`) and dependent sysmodules (`HTTP`, `HTTPS`, `SSL`, `PspnetAdhoc`) link and load cleanly without `SceNetPs`, translating `-50` into `SCE_NET_ERROR_ENETDOWN` (`0x80410132`) instead of leaving `SceNet` stubs unlinked (`0x00000000`).

### 5.3 Isolated taiHEN

During installation, `apps/manager/payload_sync.cpp` clones `ur0:tai/taihen.skprx` to `ur0:gameos/taihen.skprx`:
1. Parses the fSELF program/section headers (`0x48`, `0x58`) and inflates segment 0 via `paf::compress::Decompress` (`DecompressType_Zlib`) if compressed.
2. Replaces literal `"ux0:tai/config.txt\0"` and `"ur0:tai/config.txt\0"` occurrences in segment 0 with `"ur0:gameos/tai.txt\0"` (identical 19-byte length).
3. Appends the uncompressed patched segment 0 on a 16-byte boundary, updates SELF file size (`+0x20`) and segment descriptor (`comp = 1`), and populates `ur0:gameos/tai.txt` under `*KERNEL` with `kubridge.skprx`, `fd_fix.skprx`, and `CapUnlocker.skprx` when present in `ur0:tai/` (on upgrade, inserts `CapUnlocker.skprx` under `*KERNEL` if present and not already referenced).

---

## 6. Kernel Supervisor & Overlay

### 6.1 Storage Redirection

`setup_sd2vita_storage()` in `kernel/supervisor/gameos.c` mounts SD2Vita as `ux0:` and the Sony Memory Card as `uma0:` directly through `SceIofilemgr`:
1. Polls up to 5 seconds for `sdstor0:gcd-pp-act-a` or `sdstor0:gcd-lp-act-entire` (falling back to stock `ux0:` if absent).
2. Resolves `SceIofilemgr` `seg0` and `seg1` via `sceKernelGetModuleList` and `sceKernelGetModuleInfo`.
3. Scans `seg1` for `GameosMountPoint` structures (`sizeof == 0x38`, `fsType == 1`, `param.misc == mountData`) matching stock `seg0` descriptor offsets `0x1D594` / `0x1D740` / `0x1D924` (`3.60-CEX`) or `0x1D6EC` / `0x1D898` / `0x1DA7C` (`3.65-CEX`).
4. Unmounts `0x800`, repoints `mp_ux0->mountData` and `mp_ux0->param.misc` to resident `.data` `GameosVfsMountData` descriptors (`gcd-pp-act-a`, fallback `gcd-lp-act-entire`), mounts `0x800`, and mounts `sdstor0:xmc-lp-ign-userext` at `0xF00` (`uma0:`) if present.

### 6.2 RTC, Audio, Suspend/Resume & Universal Escape Hatch

- **RTC:** Reads `/CONFIG/DATE/{date_format,time_format,time_zone,summer_time}` via `sceRegMgrGetKeyInt`, maps the 122-entry timezone index to UTC offset minutes, and configures kernel time via `SceRtcForDriver_ACFE5A9F`.
- **Audio & display brightness:** Resolves `SceAVConfig` `seg0` and binds function pointers to the patched Thumb entry points: `+0x214D` (`sceAVConfigDisplayOn`), `+0x1985` (`sceAVConfigSetDisplayBrightness`), `+0x1F61` (`sceAVConfigSetSystemVol`), `+0x211D` (`sceAVConfigMuteOn`), and `+0x2009` (`sceAVConfigWriteRegSystemVol`). Loads initial volume and AVLS state (`21/30` cap) from `/CONFIG/SOUND/{main_volume,avls}`, initial brightness from `/CONFIG/DISPLAY/brightness` (clamped to `[21, ScePowerForDriver_D8759B55()]`), and invokes `sceAVConfigDisplayOn()` to enable speaker/headphone routing.
- **Native Suspend/Resume (`ScePower`, `SceKernelSuspend`, `SceSdstor`, `SceIofilemgr`, `SceAppMgr`):** Sets primary power switch mode to `GAMEOS_POWER_SW_MODE_PRESS_SUSPEND` (`0x2`) via `ScePowerForDriver_C1853BA7`, clears idle timers `0..2` via `ScePowerForDriver_6BC26FC7`, and registers `gameos_sys_event_handler` via `SceKernelSuspendForDriver_04C05D10`:
  - At `0x0000020E` (suspend flush, prior to `SceSdstor` suspend at `0x200`): releases OSD input hijacking, flushes dirty audio/brightness registry settings, and syncs `ux0:` and `ur0:`.
  - At `0x00004000` (suspend commit): captures live `SceRtc` context, maps `0x1C0`, `0x1C1`, and `0x1F0` 1:1 non-cacheable, and snapshots all active L1 `TTBR0`/`TTBR1` page table roots when a save-state capture is armed.
  - At `0x00010000` (resume start): copies `GameosSaveStateArgs` out of Compat SRAM (`0x1C080000`) and restores live `SceRtc` state from stock OS on state load.
  - At `0x00400000` (resume complete): re-invokes `sceAVConfigDisplayOn()` and restores volume/brightness (countering `SceAVConfig`'s suspend reset of `avConfigDisplayStarted`), notifies `uma0:` (`vfsNotifyDeviceStatus(0xF00)`), and completes save-state finalization or post-load VFS/exFAT cache refresh.
- **Universal hardware escape hatch (`L + PS + SELECT`):** Registers `escape_ctrl_cb()` directly on `SceCtrl` via `SceCtrlForDriver_FF9D4DD4` (`mask = 0x00010101`). On trigger from IRQ/sampling context, immediately calls `scePowerRequestColdReset()` and signals priority-`0x20` watchdog thread `SceGameOSEscape`; if `ScePowerMain` does not complete cold reset within 1.5 s, the watchdog forces a hardware reset directly through `SceSysconForDriver_14B99945` (`sceSysconResetDevice`).

### 6.3 Framebuffer Overlay & OSD Input Hijacking

`kernel/supervisor/overlay.c` composites four pre-rendered RGBA8888 surfaces directly onto the active application framebuffer:
- **Surfaces:** Single contiguous kernel RW memblock (`SceGameOSOverlay`) containing double-buffered HUD (`252×94`), double-buffered volume/brightness/toast OSD (`264×30`), triple-buffered PS-button GameOS OSD Menu (`296×196`, including a static-framebuffer backdrop snapshot buffer for zero-ghosting dismissal over idle or visual-novel framebuffers), and exit banner (`320×56`), rasterized using the 8×14 Terminus Bold bitmap font (`font_ter_u14b.h`).
- **OSD Menu & native input hijacking (`50 Hz`):** Pressing standalone `PS` opens or closes the centered GameOS OSD Menu (**Resume Game**, **Save State `< Slot 1..4 >`**, **Performance HUD**, **Brightness**, **Exit GameOS**). While open, `engage_input_hijack()` queries the foreground PID via `SceCtrlForDriver_DA07E970`, blocks game button/analog reads via `SceCtrlForDriver_5B708A15(pid, 1)` (while privileged `gameos.skprx` continues sampling raw input via `SceCtrlForDriver_EA1D3A34`), and disables front/rear touch delivery via `SceTouchForDriver_328E38B0(0/1, 0)`. On dismissal, `HIJACK_RELEASING` holds the block until menu action keys are released (600 ms ceiling) so dismiss inputs do not bleed into the game.
- **Shortcuts & telemetry:** `SELECT + UP` toggles the 2 Hz performance HUD (`SceThreadmgrForDriver_7E280B69` per-core idle deltas, `GAME` budget Main/CDRAM, battery, clock, 250 ms FPS); `VOL+`/`VOL-` steps volume (both held 800 ms toggles mute); `SELECT + LEFT`/`SELECT + RIGHT` steps brightness in `SceShell`'s `4094`-unit increments across `[21, maxBrightness]`.
- **Display hook:** Hooks `sceDisplaySetFrameBufInternal` via `taiHEN`. On primary-head `A8B8G8R8` flips, composites rounded-corner scanlines via `sceKernelCopyToUser`. On static framebuffers (`>= 60 ms` without flip), writes directly via `sceKernelCopyToUserProc` using the saved backdrop snapshot.

### 6.4 Exception & Crashdump Handler

`kernel/supervisor/crash.c` implements a zero-game-RAM exception handler wired through `SceAppMgrAbortHandler` and `GameosStubs`:
- **Registration & trigger:** `GameosStubs` registers `stub_coredump_a7d214a7`, `stub_coredump_340856f7`, and a return-0 `coredumpAddThread` stub in `SceSysroot` (`SceSysrootForDriver` `0xDD473B05`, `0x400B9793`, `0x9DCD0894`) during `module_start`, ensuring `SceSysrootForDriver_DABD4A47()` succeeds inside `SceKernelThreadMgr`'s exception handler (`threadMgrExcpHandlerCfunc_3`) instead of returning `SCE_ERROR_ERRNO_ENOENT` and suppressing `SceAppMgr`'s `_sceAppMgrAbort` hook. `gameos_crash_init()` registers `on_coredump_trigger()` via `gameosStubsRegisterCrashHandler()`, causing `SceCoredumpForDriver_097AA37D()` to return `1`. On an unhandled user exception or GPU crash, `SceAppMgrAbortHandler` calls `sceCoredumpTrigger()` (`0xA7D214A7`) with the debug-suspended process ID, `SceCoredumpTriggerParam`, and completion callbacks. `on_coredump_trigger()` copies the job metadata into static `.bss`, sets `g_crash_pending`, and returns task ID `1`, leaving `SceAppMgrAbortHandler` waiting on `g_appmgrCoredumpEventFlag` while the faulting process remains frozen.
- **State capture:** `gameos_main_thread` intercepts `g_crash_pending`, captures `g_last_fb`, stops the overlay (freeing `SceGameOSOverlay`), locates the faulting thread GUID via `param->crash_thid` or `sceKernelGetThreadIdList()`/`sceKernelIsThreadDebugSuspended()`, queries ARM registers via `SceThreadmgrForDriver_5022689D()`, reads `DFSR`/`DFAR`/`IFSR`/`IFAR`/`TPIDRURW` from `ThreadRegisterContext` via `sceKernelGetThreadInfoForDebugger()`, resolves `PC`, `LR`, and executable-segment stack return-address candidates against `sceKernelGetModuleList()`/`sceKernelGetModuleInfo()`, and reads up to 32 stack words via chunked `sceKernelCopyFromUserProc()`.
- **Persistence & display:** Writes the formatted report to `ur0:gameos/gameos_crash.txt` and `ux0:data/gameos_crash.txt`. Clears the entire target framebuffer to pure black (`RGBA(0, 0, 0, 255)`) via `clear_fb_black()` before compositing text row-by-row through a 3,840-byte scanline buffer, displaying `"GameOS"` in the upper-left corner beside the fault title and rendering registers, fault status/address, resolved `PC`/`LR`, stack words, and backtrace directly into the suspended application's front framebuffer via `sceKernelCopyToUserProc()` (`0` bytes allocated from `ScePhyMemPartGame`, `ScePhyMemPartGameCdram`, or `ScePhyMemPartKD`). When no usable `A8B8G8R8` framebuffer (`>= 800×480`) exists, user-FB copy fails, or `triggerReason == 1` (GPU crash), allocates a transient post-crash `SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_NC_RW` buffer (`960×544`, 64-pixel-aligned `512`-pitch `480×272` fallback), claims display ownership via `SceDisplayForDriver_B54962A1()`, and presents via `sceDisplaySetFrameBufInternal()`.
- **Clean shutdown:** After debounce, waits on `sceCtrlPeekBufferPositive()` (`X`/`O`/`START`) or `POWER` via `sceKernelDelayThreadCB()`, invokes `update_cb(1, pid, 0)`, `update_cb(1, pid, 100)`, and `finish_cb(1, pid, 0, path, path_len, 0)` (populating `g_appmgrCoredumpState.processId` and unblocking `SceAppMgrAbortHandler`'s `appmgrGetShellApp() == NULL` path), frees any transient KD framebuffer, and cold-resets to stock Enso.

### 6.5 Bare-Metal LZ4 Save-State Subsystem

GameOS implements Dejavu-style full-system save states on SD2Vita (`ux0:gameos/savestates/<TITLEID>/slot<1..4>.{gsv,meta}` + `slot<1..4>_save/`) with zero bare-metal filesystem metadata writes:

- **Compat SRAM partition (`0x1C000000..0x1C1FFFFF`, 2 MiB, `include/gameos_savestate.h`):**
  - `0x1C000000..0x1C0FFFFF` (1 MiB, mapped Outer/Inner WBWA cached `TEX=1, C=1, B=1, S=1`, `SCTLR = 0x00C5187D` with unaligned access enabled): `savestate.bin` (~25 KiB `.text/.rodata` + ~187 KiB `.bss` holding 20 KiB `mapped_bitmap`, 20 KiB `nonzero_bitmap`, 16 KiB LZ4 hash table, 64 KiB raw/compressed chunk buffers, and Read-Only FatFs state), `GameosSaveStateArgs` (`0x1C080000`), and Core 0 stack (`0x1C100000` downward).
  - `0x1C100000..0x1C1FFFFF` (1 MiB, mapped Normal Non-Cacheable `TEX=1, C=0, B=0`): 16 KiB ARMv7 L1 page table (`0x1C100000`), 16 KiB SDIF1 ADMA2 descriptor ring (`0x1C104000`, 2048 entries), 4-core NC barrier (`0x1C108000`), 512 KiB contiguous ADMA2 DMA bounce buffer (`0x1C110000`), and 448 KiB LBA extent table (`0x1C190000`, up to 57,342 fragments).
- **Bare-metal execution (`boot/savestate/`):**
  - `start.S`: Synchronizes all four cores with MMU/caches disabled, parks cores 1–3 in `WFE` inside Compat SRAM, invokes `SMC 0x16A(1)` (PL310 L2 clean+invalidate) and `SMC 0x117` (CDRAM enable), builds the 1:1 L1 table covering Compat SRAM, `0x1F0..0x1FF`, CDRAM (`0x200..0x27F`), LPDDR2 (`0x402..0x5FF`), and SoC MMIO (`0xE00..0xE3F`), and runs `savestate_main()`. On exit, cleans+invalidates all 32 KiB L1D via `DCCISW`, flushes PL310 L2 via `SMC 0x16A(1)`, disables MMU/caches, invalidates I/BP/TLB on all four cores, and jumps synchronously to `compatSramResume` (`0x1F000000`).
  - `hw_syscon.c` & `sdif1.c`: Initializes SPI0 (`0xE0A00000`), GPIO0 (`0xE20A0000`), and Syscon (`0x0888` SD power + Pervasive `0xE3100194` bit 0 + model-aware `sdifConfig[1]` / `sdifMode`), brings up SDIF Port 1 (`0xE0C00000`) in 4-bit 50 MHz High-Speed (48 MHz controller clock, 24 MHz fallback) polling + 32-bit ADMA2 multi-block `CMD18`/`CMD25` mode, toggles GameCard LED during bursts, and executes full power-off teardown prior to OS resume. On unrecoverable LOAD failure, executes Syscon cold reset (`0x0091` clear scratchpad `0x0C` + `0x00C0` transition `0x10`).
  - **Read-Only extent resolution & `GSV1` format (`ff_ro/`, `lz4_tiny.c`, `main.c`):** Mounts SD2Vita read-only via FatFs (`FF_FS_READONLY = 1`, `FF_FS_EXFAT = 1`, `FF_USE_FASTSEEK = 1`) solely to build the file's `CREATE_LINKMAP` cluster chain and convert it in-place into `(lba, sectors)` extents, unmounting immediately before bulk I/O. Sector 0 stores `GameosStateHeader` (`"GSV1"`, FW version, profile, counts, header/data IEEE CRC32, written last for atomic commit); sector 1 stores `SceSysconResumeContext` (`0x1F001000`, `0x68` B); sectors `2..257` store 128 KiB Venezia SPRAM (`0x1F840000`); sectors `258..337` store the 20 KiB `mapped_bitmap` and 20 KiB `nonzero_bitmap` covering `[0x40200000, 0x60000000)` and `[0x20000000, 0x28000000)`. On SAVE, `walk_l1_table()` handles 16 MiB Supersections, 1 MiB Sections, 64 KiB Large Pages, and 4 KiB Small Pages; all-zero pages are omitted (`Zero-Page Skip`) and non-zero pages are packed in 64 KiB framed LZ4 blocks (`raw_size`, `comp_size`, raw fallback when incompressible).
- **Kernel SAVE & post-LOAD coherence (`kernel/supervisor/savestate.c`, `savestate_resume.S`):** Prior to soft reset, `gameos.skprx` backs up `ux0:user/00/savedata/<TITLEID>/` to `slot<N>_save/`, pre-allocates `slot<N>.gsv` to worst-case budget size, writes preliminary `slot<N>.meta` (`valid = 0`), syncs `ux0:`, and hooks `SceSysconForDriver_E26488B9` to redirect `SceSysconResumeContext->resumeEntry` to `gameos_savestate_resume_trampoline` (which restores original `resumeEntry` at `0x1F001000 + 0x0C` before entering `0x1C000000`). On post-SAVE resume (`0x400000`), `gameos.skprx` waits for `sdstor0:gcd-lp-act-entire`, truncates `slot<N>.gsv` via `ksceIoChstat(SCE_CST_SIZE)` to `actual_bytes`, commits `slot<N>.meta` (`valid = 1`), and displays a summary toast. On post-LOAD resume (entered from stock OS via `GameosLoader::gameosLoaderLoadState` + `load_state_trampoline.S`), `gameos.skprx` restores live stock `SceRtc` state at `0x10000`, waits for SD2Vita re-init at `0x400000`, and executes full `SceIofilemgr`/`SceExfatfs` buffer/file-cache invalidation, `UVFAT_Mount` remount (enabled via `0xBF00BF00` NOP patch at `SceExfatfs` `seg0 + 0x140FE`), and vnode/fnode re-resolution before application threads unfreeze.

### 6.6 Process Lifecycle

`gameos_main_thread` waits 600 ms for `SceSysStateMgr::afterBoot()`, reads the target SELF path from `ur0:gameos/boot.cfg`, registers the suspend/resume handler, save-state hooks, escape hatch, and crash handler, launches the target via `sceAppMgrLaunchAppForDebugger()`, writes budget, `PhyMemPart`, and module logs to `ur0:gameos/gameos_log.txt` and `ux0:data/gameos_log.txt`, and polls `gameos_crash_is_pending()`, `g_exit_requested`, and `sceKernelGetProcessStatus(pid)` (`GAMEOS_PROCESS_STATE_EXITED == 4`). Upon crash, termination, or OSD exit selection, it runs the crashdump handler (on exception) or displays the exit banner (on OSD exit), stops the overlay thread, releases hooks, flushes logs, and calls `scePowerRequestColdReset()`.

---

## 7. Userspace Tools

### 7.1 GameOS Manager

`apps/manager/` (`GMOS00000`) runs under stock `3.60` or `3.65` Enso using `SCE_SYSMODULE_INTERNAL_PAF` and `SCE_SYSMODULE_INTERNAL_COMMON_GUI_DIALOG` (`0x8000000C`):
- **Unspoofable real-firmware detection (`payload_sync.cpp`, `gameos_loader.c`):** Bypasses HENkaku version spoofing (e.g. 3.73/3.74) via a three-layer probe chain (`gameos_detect_real_fw()`):
  1. **Kernel syscall (`GameosLoader::gameosLoaderGetRealFwVersion`, `0x0C0EE181`):** Inspects live `SceSysmem` `tai_module_info_t.module_nid` (`0x3380B323` = `3.60-CEX`, `0x4DC73B57` = `3.65-CEX`, `0x508C7182` = `3.68-CEX`, `0xDCF937EF` = `3.74-CEX`) with fallback to `SceKblParam->current_fw_version` (`ksceKernelSysrootGetKblParam() + 0x04`, populated by `second_loader`).
  2. **In-process `SceLibKernel` fingerprint:** Enumerates loaded modules via `sceKernelGetModuleList()`/`sceKernelGetModuleInfo()` and reads `SceLibKernel` `seg0` `SceModuleInfo.fingerprint` (`0xF9C9C52F` = `3.60-CEX`, `0x016A1B6F` = `3.65-CEX`, `0x89253458` = `3.68-CEX`, `0xC1D3CF03` = `3.74-CEX`).
  3. **On-flash signed SELF `SceAppInfo.version`:** Reads plaintext `SceAppInfo` (`+0x38` → `+0x10`, `(app_ver >> 16) & 0xFFFF0000`) from `vs0:sys/external/libshellsvc.suprx` (with `os0:us/libkernel.suprx` and `os0:kd/sysmem.skprx` fallbacks).
- **Weak syscall detection:** `is_loader_stub_linked()` reads the first ARM instruction at `(uintptr_t)gameosLoaderGetStatus & ~1` and tests `(insn & 0xFFF0F000) == 0xE300C000` (`MOVW r12, #imm`), distinguishing a resolved kernel syscall from an unresolved weak stub.
- **Native PAF page transitions:** Page pushes invoke `Plugin::PageOpen` with `TransitionType_SlideFromRight` (`450 ms`, `FUNC_EXPO_OUT_29`, `fade = false`) paired with `prev->Hide(paf::common::transition::Type_SlideFromLeft1)`; page pops invoke `Plugin::PageClose` with `TransitionType_SlideFromRight` paired with `parent->Show(paf::common::transition::Type_SlideFromLeft1)`. Root entry uses `TransitionType_Fadein1` (`220 ms`). A `460 ms` transition cooldown and `Plugin::PageRoot()` residency check prevent re-entrant overlap.
- **Dual-firmware payload packaging & safety interlock (`payload_sync.cpp`):** `GameOS.vpk` bundles 38 firmware-specific files under `data/fw360/` and 38 under `data/fw365/`, plus shared `data/{gameos_loader.skprx,psp2config.txt,psp2cfg_n.txt,kd/net_ps_stub.skprx,sync_stamp.txt}`. Installation selects `fw360/` or `fw365/` strictly from the unspoofed real firmware, refuses unsupported firmware versions, and records `"3.60\n"` or `"3.65\n"` in `ur0:gameos/.fw_target`. Both `gameos_loader.skprx` (`gameosLoaderCheckProfile()`, `stage_boot_payload()`) and `GameOS.vpk` enforce `.fw_target == host_fw` prior to warm reset, preventing cross-firmware kernel boot. Selecting **Profile** in **Start GameOS** opens Sony's native `common_resource.rco` `PopupListView` Style 1 right-side glass selection sheet (`0x84C1CAF8`, `Type_SlideFromRight1`, modal capture via `ScePafWidget_42C5A4D4` with Circle/outside-tap cancel via `0x00020019`, and native checkmark `0x3E7E52E9` on the active profile) to choose between `Default`, `Venezia`, `Networking`, and `Venezia + Networking` before launching **Memory Test** or any installed application.
- **Visibility-prioritized lazy app list (`app_scanner.cpp`, `launcher_ui.cpp`):** Background worker `app_lazy_worker_thread` scans `ux0:app/` (`gameos_enumerate_app_dirs()`), excluding `PspEmu`/PS1 titles and retail PFS titles (`ux0:app/<TITLEID>/sce_pfs`) before populating `ListView` without blocking the UI thread. Atomic per-entry state transitions (`META_PENDING → META_LOADING → META_READY`) resolve `param.sfo` (`gameos_resolve_app_meta()`) for live visible cells first, decode `icon0.png` surfaces only for live visible cells, and resolve offscreen metadata gently in the background. The main UI thread binds ready surfaces and enforces a bounded LRU cache (`ICON_CACHE_MAX = 24`) by evicting the oldest offscreen `graph::Surface` handles.
- **Persistent developer notice overlay:** Mirrors `3.650.011-TOOL` `SceShell`'s DevKit expiration overlay (`page_dev_notice` opened at `overwrite_draw_priority = 6`, input-deactivated) with a dynamically instantiated `paf::ui::Text` widget (`TextStyleAttribute_Color = (1, 1, 1, 1)`, `TextStyleAttribute_BackColor = (1, 0, 0, 1)`, `TextStyleAttribute_Bold = true`, `TextStyleAttribute_Point = 20.0`, `ADJUST_CONTENT`, `ALIGN_LEFT`, `pos = (-465, -252)`), rendering `"★ DEVELOPER USE ONLY"` above all pages, popups, and dialogs.
- **Load Save State (`savestate_mgr.cpp`, `launcher_ui.cpp`, `gameos_loader.c`):** **Start GameOS → Load Save State** scans `ux0:gameos/savestates/<TITLEID>/slot<1..4>.meta`, displays valid states newest-first with title icon, slot, size, timestamp, and firmware tag, verifies `meta.fw_version == host_fw` and `gameos_loader.skprx >= 0x00010300`, restores `slot<N>_save/` into `ux0:user/00/savedata/<TITLEID>/` via stock `sceIo*` + `sceIoSync("ux0:", 0)`, shuts down `ScePaf`, and invokes `GameosLoader::gameosLoaderLoadState()`. `gameos_loader.skprx` captures live stock `SceRtc` `seg1` (`0x1C0` bytes via `SceModulemgrForDriver_1D9E0F7E`), stages `load_state_trampoline.bin`, `savestate.bin`, and `GameosSaveStateArgs` in `GameosStageBuf`, and triggers soft reset.
- **Boot handoff:** Writes the target SELF path to `ur0:gameos/boot.cfg`, invokes `paf::Framework::RequestShutdown()`, and calls `gameosLoaderBoot()` with the selected profile's `nsbl_path` and `bundle_path` after `Framework::Run()` returns.

### 7.2 Memory Test

`apps/memtest/main.c` (`ux0:app/GMOS00000/memtest.self`) validates the memory map, Cortex-A9 L1 supersections, and SGX543 MMU on hardware across seven stages:
1. **Simultaneous LPDDR2 Main RAM:** Allocates all available `USER_RW` (16 MiB + 1 MiB chunks), writes unique per-block Weyl sequences (`x ^= x >> 16; x += 0x9E3779B9`) across every 32-bit word, verifies and bit-inverts in place, and verifies the inverted readback.
2. **Simultaneous CDRAM:** With all LPDDR2 blocks held, allocates all remaining `USER_CDRAM_RW` (4 MiB + 1 MiB chunks, totaling 128 MiB with GXM's 16 MiB parameter buffer and 4 MiB framebuffers) and runs full word-for-word write and verify passes.
3. **SGX543 DMA round-trip:** Maps the highest 16 MiB LPDDR2 block and highest 4 MiB CDRAM block via `sceGxmMapMemory()`, fills both destinations with poison patterns (`0xDEADBEEF`, `0xCAFEBABE`), executes two 1024×1024 `RAW32` `sceGxmTransferCopy` transfers (`Hi-Main → Hi-CDRAM → Hi-Main`), and verifies every word of both destinations.
4. **PhyCont:** Frees LPDDR2/CDRAM pools, allocates all `USER_MAIN_PHYCONT_RW`, and executes write, verify+invert, and complement-verify passes.
5. **Single-block contiguity:** Allocates and verifies the maximum single contiguous `USER_RW` block (`>= 440 MiB` on Default) and a single 96 MiB linear `USER_CDRAM_RW` block spanning the legacy `0x27000000`/`0x67000000` boundary, including `sceGxmMapMemory()` over the full 96 MiB.
6. **Expanded uncached GPU arena (`USER_RW_UNCACHE`):** Allocates `>= 340 MiB` across `SceKernelUserUncache` (`0x69000000..0x7FFFFFFF`), verifies lowest VA in `[0x69000000, 0x70000000)` in the reclaimed window, maps all blocks simultaneously via `sceGxmMapMemory()`, performs 100% write + readback verification, and executes a 4 MiB SGX543 `sceGxmTransferCopy` round-trip from the reclaimed `0x69xxxxxx` block through CDRAM.
7. **Hardware MMU superpages & TLB latency:** Invokes `GameosRuntime::gameosRuntimeInspectMapping` (`0x474D5202`) across the Stage 5 single Main block, Stage 5 96 MiB CDRAM block, and Stage 6 uncached GPU blocks to verify ARMv7 16 MiB Supersections (`PAR[1] == 1`) and `SceGpuEs4` 4 MiB GPU PDEs (`pageShift == 22`, PDE flags `0xB`, `entryCount == 1`), and executes a 384 MiB L1D-resident strided pointer-chase (`384 × 1 MiB` stride, 12 KiB working set) measuring per-access micro-TLB latency.

### 7.3 GameOS SDK

`sdk/` builds a standalone static VitaSDK library (`libgameos_sdk.a`, `sdk/include/gameos_sdk.h`, distributed in `dist/sdk/`) allowing applications to detect GameOS and warm-boot themselves directly from stock LiveArea:
- **Self-contained weak stubs (`sdk/src/gameos_stubs.S`):** Declares weak `.vitalink.fstubs` entries (`0x00010008`) for `GameosLoader` (`0x914F6F80`: `gameosLoaderBoot`, `gameosLoaderGetStatus`, `gameosLoaderCheckProfile`, `gameosLoaderWriteBootCfg`) and `GameosRuntime` (`0x474D5254`: `gameosRuntimeGetVersion`), allowing a single `SAFE` or `UNSAFE` `eboot.bin` to execute safely on stock Enso (with or without `gameos_loader.skprx`) and inside GameOS.
- **Runtime detection, install verification & stock-OS dialog booter (`sdk/src/gameos_booter.c`):** `gameosSdkIsGameOS()` (aliased as `gameosSdkIsRunningInGameOS()`) checks `gameosRuntimeGetVersion()` via weak-stub instruction inspection (`MOVW r12, #imm`) with a `>= 384 MiB` `sceKernelGetFreeMemorySize()` fallback. `gameosSdkCheckInstallStatus(profile)` validates `ur0:gameos/` profile payloads (via kernel-mode `gameosLoaderCheckProfile()` when active so `SAFE` processes bypass `ur0:` sandboxing) and `gameos_loader.skprx` readiness. On stock OS (`gameosSdkIsGameOS() == 0`), `gameosSdkBootEx()` / `gameosSdkBootSelf(profile)` runs native `SceMsgDialog` prompts over `SceCommonDialog_stub_weak` (managing a transient double-buffered `SceGxm` display queue when no `present_cb` is supplied) to guide installation via the GameOS app if missing and to confirm rebooting `<game>` (resolved via `sceAppMgrAppParamGetString`) into GameOS before writing `ur0:gameos/boot.cfg` (via `gameosLoaderWriteBootCfg()`) and invoking `gameosLoaderBoot()`. Inside GameOS, all booter calls return `GAMEOS_SDK_ALREADY_IN_GAMEOS` immediately without invoking `SceCommonDialog`.

---

## 8. Constraints & Compatibility

- **Firmware pinning:** All VA/file-offset patches, `SceIofilemgr` `seg0` offsets, `SceAVConfig` offsets, `SceGpuEs4` `seg1 + 0x1030` (`processMemoryContexts`) offset, and kernel NIDs target **`3.600.011-CEX` (`0x03600011`)** and **`3.650.011-CEX` (`0x03650011`)**; `gameos_loader.skprx` rejects any other real host firmware (`GAMEOS_ERR_UNSUPPORTED_FW`) or mismatched `ur0:gameos/.fw_target` (`GAMEOS_ERR_FW_MISMATCH`), and `savestate.bin` rejects cross-firmware state loads (`GAMEOS_SS_ERR_FW_MISMATCH`).
- **Power management & save states:** Short-press `POWER` executes native Suspend/Resume with built-in SD2Vita wake and `SceIofilemgr` FD preservation; `PS` opens the GameOS OSD Menu with `SceCtrl`/`SceTouch` input hijacking; `L + PS + SELECT` cold-resets back to stock Enso. Save states require SD2Vita mounted as `ux0:`.
- **Omitted services:** `SceShell`, `SceCommonDialog`, `SceWlanBt`, `SceBt`, `SceCamera`, `SceAudioIn`, `SceHid`, `SceCompat`, `SceUdcd`, `SceMtpIf`, `SceUsbServ`, and `SceUsbstorVStor` are omitted; their user syscall libraries are stubbed by `GameosStubs` (`SCE_ERROR_ERRNO_ENODEV`) and `SceShellSvc` returns a disconnected `IPMI::ClientImpl` so callers receive clean errors instead of crashing. On non-networking profiles, `GameosNetPsStub` stubs `SceNetPsForSyscalls` with `-SCE_NET_ENETDOWN` so `SceNet`/`SceLibNetCtl` load cleanly offline; applications requiring an active loopback/BSD socket stack (`lo0 = 127.0.0.1`) should boot with `GAMEOS_PROFILE_NETWORK` or `GAMEOS_PROFILE_VENEZIA_NETWORK`. Applications requiring hardware video decode (`SceAvcodec` / Venezia) should boot with `GAMEOS_PROFILE_VENEZIA` or `GAMEOS_PROFILE_VENEZIA_NETWORK`.
- **Application allocators:**
  - `newlib` defaults to a fixed 128 MiB `USER_RW` heap (`_newlib_heap_size_user`); dynamic sizing should query `sceKernelGetFreeMemorySize()` or use `SceLibc` with `SCE_LIBC_HEAP_SIZE_EXTENDED_ALLOC_NO_LIMIT`.
  - `SceKernelUserUncache` provides 368 MiB VA (`0x69000000..0x7FFFFFFF`, direct non-ACP SGX543 path) and `SceKernelUserMain` provides 1,264 MiB VA (`0x81000000..0xCFFFFFFF`, ACP-coherent cached path). Upstream `vitaGL` clamps uncached `VGL_MEM_RAM` to 200 MiB (`0xC800000`) unless `vglUseCachedMem(GL_TRUE)` is enabled, auto-sizes `VGL_MEM_PHYCONT` from `size_phycont` (1 MiB on non-Venezia profiles, 26 MiB on Venezia profiles), and uses `vglUseExtraMem()` (default `GL_TRUE`) strictly to allow spillover into the mapped `newlib` heap once all internal mempools are exhausted.
