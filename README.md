# PSP2 GameOS
**DEVELOPER USE ONLY** 

A minimal, shell-less gaming OS environment for PSP2 (3.60/3.65 Enso) that warm-resets the kernel into a stripped configuration to reclaim more memory (max main: 482 MiB, max CDRAM: 128 MiB) for applications.

## Requirements

- **3.60 Enso or 3.65 Enso**
- SD2VITA as `ux0:`

## Installation & Usage

1. Install `GameOS.vpk`.
2. Open **GameOS → Manage GameOS → Install** to populate `ur0:gameos/` and copy `ur0:tai/gameos_loader.skprx`.
3. Add `ur0:tai/gameos_loader.skprx` under `*KERNEL` in `ur0:tai/config.txt` and reboot:
   ```ini
   *KERNEL
   ur0:tai/gameos_loader.skprx
   ```
4. Launch an app through **GameOS → Start GameOS** (or directly from LiveArea for apps using the GameOS SDK).
5. Press **POWER** or **PS + START** (or exit the app) to reboot cleanly back to stock Enso. Hold **POWER** for 5–10 seconds if an app freezes.

## GameOS controls

* Power, or PS+START: Exit GameOS and return to Enso
* SELECT+UP: Toggle overlay (FPS, CPU, BAT, MEM, time)
* SELECT+LEFT, SELECT+RIGHT: Brightness adjustment

GameOS uses the "max overclock" already, so there's no need to manually adjust clock speeds.  

## Documentation

- [Developer's Guide](docs/DEVELOPING.md) — integrating the GameOS SDK and writing homebrew for GameOS
- [Architecture Reference](docs/ARCHITECTURE.md) — kernel internals, boot chain, memory layout, and binary patches

## License

Licensed under the [GNU General Public License v3.0 or later](LICENSE) (`GPL-3.0-or-later`). The bundled Terminus bitmap font (`kernel/supervisor/font_ter_u14b.h`) is licensed under the SIL Open Font License 1.1 (`OFL-1.1`).
