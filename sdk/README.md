# GameOS SDK

Static C/ASM VitaSDK library (`libgameos_sdk.a`, header `gameos_sdk.h`) enabling PSP2 user applications to detect the GameOS runtime, inspect installed profiles, present stock-OS `SceCommonDialog` boot prompts, and warm-boot directly into GameOS from stock `3.60-CEX` or `3.650.011-CEX` Enso.

## Weak Syscall ABI

`src/gameos_stubs.S` embeds weak `.vitalink.fstubs` descriptors (`flags = 0x00010008`, `SCE_MODULE_IMPORT_WEAK`) for both kernel interfaces:

| Library | LibNID | Export | Function NID | Active Environment |
| --- | --- | --- | --- | --- |
| `GameosLoader` | `0x914F6F80` | `gameosLoaderBoot` | `0x65D37B4F` | Stock Enso (`ur0:tai/gameos_loader.skprx`) |
| `GameosLoader` | `0x914F6F80` | `gameosLoaderGetStatus` | `0xE9F99A09` | Stock Enso (`ur0:tai/gameos_loader.skprx`) |
| `GameosLoader` | `0x914F6F80` | `gameosLoaderCheckProfile` | `0x0001214A` | Stock Enso (`ur0:tai/gameos_loader.skprx` >= v1.1) |
| `GameosLoader` | `0x914F6F80` | `gameosLoaderWriteBootCfg` | `0xD379386F` | Stock Enso (`ur0:tai/gameos_loader.skprx` >= v1.1) |
| `GameosLoader` | `0x914F6F80` | `gameosLoaderGetRealFwVersion` | `0x0C0EE181` | Stock Enso (`ur0:tai/gameos_loader.skprx` >= v1.2) |
| `GameosRuntime` | `0x474D5254` | `gameosRuntimeGetVersion` | `0x474D5201` | GameOS (`ur0:gameos/gameos_stubs.skprx`) |

`gameosLoaderCheckProfile` and `gameosLoaderWriteBootCfg` execute `ur0:gameos/` checks and `boot.cfg` writes under kernel thread access level (`0x80`, `KERNEL_PID`), so both `SAFE` and `UNSAFE` homebrew executables can verify payloads and warm-boot into GameOS without extended user filesystem privileges.

`SceCommonDialog` is linked via `SceCommonDialog_stub_weak` and is only ever invoked while running on stock Vita OS (`gameosSdkIsGameOS() == 0`). Inside GameOS, all booter functions immediately return `GAMEOS_SDK_ALREADY_IN_GAMEOS` without touching `SceCommonDialog` or `SceGxm`.

Resolution detection inspects the first 32-bit ARM instruction at `(uintptr_t)fn & ~1u`:

```c
(insns[0] & 0xFFF0F000u) == 0xE300C000u  /* MOVW r12, #syscall_num */
```

When `gameosRuntimeGetVersion` is unresolved and `gameosLoaderGetStatus` is also unresolved, `gameosSdkIsGameOS()` falls back to `sceKernelGetFreeMemorySize()` and checks `size_user >= 384 MiB` (above the stock 365 MiB extended-memory ceiling).

## Profiles

`GameosProfile` selects a 2-bit combination of the 26 MiB Venezia `ScePhyMemPartPhyCont` reservation and the `SceNetPs` networking stack:

| Enum Constant | Value | Main RAM | PhyCont | KD | CDRAM | Boot Artifacts (`ur0:gameos/`) |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| `GAMEOS_PROFILE_DEFAULT` | `0` | 482 MiB | 1 MiB | 24 MiB | 128 MiB | `nsbl.bin`, `boot_bundle.bin`, `psp2config.txt` |
| `GAMEOS_PROFILE_VENEZIA` | `1` | 457 MiB | 26 MiB | 24 MiB | 128 MiB | `nsbl.bin`, `boot_bundle_venezia.bin`, `psp2config.txt` |
| `GAMEOS_PROFILE_NETWORK` | `2` | 480 MiB | 1 MiB | 26 MiB | 128 MiB | `nsbl_net.bin`, `boot_bundle_net.bin`, `psp2cfg_n.txt` |
| `GAMEOS_PROFILE_VENEZIA_NETWORK` | `3` | 455 MiB | 26 MiB | 26 MiB | 128 MiB | `nsbl_net.bin`, `boot_bundle_venezia_net.bin`, `psp2cfg_n.txt` |

- `GAMEOS_PROFILE_VENEZIA` and `GAMEOS_PROFILE_VENEZIA_NETWORK` restore the stock 26 MiB `ScePhyMemPartPhyCont` partition required by `SceAvcodec` / Venezia hardware video decoding (`SceVideodec` / `SceAvPlayer`).
- `GAMEOS_PROFILE_NETWORK` and `GAMEOS_PROFILE_VENEZIA_NETWORK` expand `ScePhyMemPartKD` to 26 MiB and load patched `SceNetPs` (with automatic `lo0 = 127.0.0.1/8` interface configuration and bypassed CEX reserved-port `EACCES`), `SceSysmodule` (`libnetctl.suprx` redirect), and offline-safe `SceLibNetCtl`.

## API Reference

Header: `include/gameos_sdk.h`

### Error Codes (`GameosSdkErr`)

| Constant | Value | Meaning |
| --- | ---: | --- |
| `GAMEOS_SDK_ALREADY_IN_GAMEOS` | `1` | Caller is already executing inside GameOS |
| `GAMEOS_SDK_OK` | `0` | Operation succeeded |
| `GAMEOS_SDK_ERR_INVALID_ARG` | `-1` | Null or empty pointer / invalid struct size |
| `GAMEOS_SDK_ERR_BAD_PROFILE` | `-2` | `profile >= GAMEOS_PROFILE_COUNT` |
| `GAMEOS_SDK_ERR_NOT_INSTALLED` | `-3` | Required `ur0:gameos/` payload file missing or zero-length |
| `GAMEOS_SDK_ERR_LOADER_INACTIVE` | `-4` | `gameos_loader.skprx` syscall not linked or returned error |
| `GAMEOS_SDK_ERR_TITLE_ID` | `-5` | `sceAppMgrAppParamGetString(0, 12, ...)` failed or length != 9 |
| `GAMEOS_SDK_ERR_CFG_WRITE` | `-6` | Failed to write or sync `ur0:gameos/boot.cfg` |
| `GAMEOS_SDK_ERR_BOOT_FAILED` | `-7` | `gameosLoaderBoot()` returned negative status |
| `GAMEOS_SDK_ERR_CANCELED` | `-8` | User declined or canceled the stock-OS confirmation dialog |
| `GAMEOS_SDK_ERR_DIALOG_FAILED` | `-9` | Transient `SceGxm` or `SceMsgDialog` initialization failed |
| `GAMEOS_SDK_ERR_LOADER_OUTDATED` | `-10` | `SAFE` caller requires `gameos_loader.skprx` >= v1.1 for kernel `ur0:` access |

### Install Status (`GameosSdkInstallStatus`)

| Constant | Value | Meaning |
| --- | ---: | --- |
| `GAMEOS_SDK_STATUS_READY` | `0` | Profile payloads and `gameos_loader.skprx` are ready |
| `GAMEOS_SDK_STATUS_IN_GAMEOS` | `1` | Already running inside GameOS |
| `GAMEOS_SDK_STATUS_NOT_INSTALLED` | `2` | Required `ur0:gameos/` payloads are missing |
| `GAMEOS_SDK_STATUS_LOADER_INACTIVE` | `3` | `ur0:tai/gameos_loader.skprx` is not active |
| `GAMEOS_SDK_STATUS_BAD_PROFILE` | `4` | Invalid `GameosProfile` value |
| `GAMEOS_SDK_STATUS_LOADER_OUTDATED` | `5` | Installed `gameos_loader.skprx` predates `SAFE` support |

### Functions

- `int gameosSdkIsGameOS(void)` / `int gameosSdkIsRunningInGameOS(void)`: Returns `1` inside GameOS, `0` on stock PSP2 system software.
- `uint32_t gameosSdkGetRuntimeVersion(void)`: Returns `GAMEOS_RUNTIME_VERSION` (`0x00010000`) inside GameOS, `0` otherwise.
- `int gameosSdkIsLoaderActive(uint32_t *out_version)`: Returns `1` when `gameos_loader.skprx` is loaded and writes its version to `out_version` (optional).
- `int gameosSdkGetProfileInfo(GameosProfile profile, GameosSdkProfileInfo *out)`: Populates name, partition sizes, feature flags, and `ur0:gameos/` paths for `profile`.
- `int gameosSdkIsProfileInstalled(GameosProfile profile)`: Verifies presence and non-zero size of all `ur0:gameos/` payload files required by `profile`.
- `int gameosSdkIsInstalled(void)`: Equivalent to `gameosSdkIsProfileInstalled(GAMEOS_PROFILE_DEFAULT)`.
- `GameosSdkInstallStatus gameosSdkCheckInstallStatus(GameosProfile profile)`: Returns installation and kernel-loader readiness for `profile` (`ur0:gameos/` payload check takes precedence over loader status).
- `void gameosSdkBootOptionsInit(GameosSdkBootOptions *opt, GameosProfile profile)`: Zero-initializes `GameosSdkBootOptions` and sets `size` and `profile`.
- `int gameosSdkBootEx(const GameosSdkBootOptions *opt)`: Full booter entry point. On stock OS (when `GAMEOS_SDK_BOOT_FLAG_NO_DIALOG` is not set), checks `gameosSdkCheckInstallStatus()`, displays a native `SceMsgDialog` directing the user to install via the GameOS app when missing, and displays a Yes/No confirmation dialog (`"Boot GameOS? ... <game> ..."`) before writing `ur0:gameos/boot.cfg` and invoking `gameosLoaderBoot()`. When `opt->present_cb` is `NULL`, initializes and tears down a transient double-buffered `SceGxm` display queue automatically.
- `int gameosSdkBootPath(const char *self_path, GameosProfile profile)`: Convenience wrapper around `gameosSdkBootEx()` for an explicit SELF path.
- `int gameosSdkBootSelf(GameosProfile profile)`: Convenience wrapper around `gameosSdkBootEx()` that resolves `ux0:app/<TITLEID>/eboot.bin` and the application's display title from `SceAppMgr`.

## CMake Integration

### Subdirectory Build

```cmake
add_subdirectory(path/to/PSP2-GameOS/sdk ${CMAKE_CURRENT_BINARY_DIR}/gameos_sdk)
target_link_libraries(my_app GameOS::sdk)
```

### Prebuilt Distribution (`dist/sdk/`)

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

## Self-Boot Sequence

Applications that promote from LiveArea into GameOS invoke `gameosSdkBootSelf()` early in `main()` before allocating large heaps or initializing graphics:

```c
#include "gameos_sdk.h"

int main(void)
{
	if (!gameosSdkIsGameOS())
		(void)gameosSdkBootSelf(GAMEOS_PROFILE_DEFAULT);

	/* Executes inside GameOS, or falls through on stock Enso if declined or not installed. */
	...
}
```

Applications that already own an active `SceGxm` / VitaGL loop can supply a frame-present callback via `GameosSdkBootOptions::present_cb` (for example, wrapping `vglSwapBuffers(GL_TRUE)`), or set `GAMEOS_SDK_BOOT_FLAG_NO_DIALOG` to suppress SDK dialogs when rendering custom UI.

See `example/main.c` and `example/CMakeLists.txt` for a complete buildable target.
