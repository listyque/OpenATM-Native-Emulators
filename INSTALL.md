**English** · [Русский](INSTALL.ru.md)

# ARMv7 core updates

For **existing installations** on XGB35 and Project X. Extract the ZIP on your PC. Each update replaces one file. Stop if that file is missing. A fresh card needs a compatible runtime first.

| Entry point | Download | Existing file to replace |
| --- | --- | --- |
| OpenATM Retro Launcher · NES | [FCEUmm · musl](downloads/OpenATM-NES.zip) | `openatm/emulators/cores/fceumm_libretro.so` |
| PORTS · N64 Native | [N64 · ARM JIT + NEAD](downloads/OpenATM-N64.zip) | `ports/openatm-n64-rc1/native.so` |
| PORTS · ATM PSX | [PSX · ARM JIT + CHD](downloads/OpenATM-PSX.zip) | `ports/openatm-psx-rc1/atm-psx.so` |
| RetroArch · SuperX / Onion | [FCEUmm · glibc](downloads/RetroArch-ARMv7-glibc-NES.zip) | `fceumm_libretro.so` in your current core directory |

[Checksums](downloads/SHA256SUMS) · [Build guide](BUILD.md) · [Firmware and recovery](https://github.com/listyque/OpenATM/blob/main/install/README.md)

## Install and roll back

1. Power off. Back up the entire card, settings and saves. Save the original library separately on your PC and note its path.
2. In your downloads folder run `Get-FileHash .\OpenATM-NES.zip -Algorithm SHA256` in PowerShell, substituting the archive you chose. Check all 64 characters against SHA256SUMS. Download again if they differ.
3. Copy only the listed library to the matching location. Keep OpenATM-Guides on your PC for notices and source files. Preserve file permissions on Linux partitions. Eject the card safely.
4. Boot and test with your own game. **A** selects, **B** goes back in OpenATM. If launching returns to the menu or the screen stays black, power off, restore the original library and retry the same game.

## Launch checks

* **NES** — select FC in Launcher and open a known .nes file. FDS also uses FCEUmm. Supply required system files separately.
* **N64 and PSX** — use the existing PORTS shortcuts with SGX and GLES2. Default shortcuts expect your own `Roms/N64/OpenATM N64.z64` or `Roms/PS/OpenATM PSX.chd`. Keep your originals. For custom shortcuts match the file stem to the .sh filename. The standard N64 and PS entries in Retro Launcher load different cores.
* **SuperX and Onion** — check the RetroArch core directory and architecture. Use the glibc variant for 32-bit ARMv7 hard-float with NEON and glibc. Reference locations are `cfw/retroarch/cores` and `RetroArch/.retroarch/cores`. Select FCEUmm under Load Core and a .nes file under Load Content. Compatibility depends on your build.

## Status

Preview builds. Host N64 CPU and PSX SPU tests passed. ARM QEMU passed 4096 JIT checks and 262,144 GTE vectors. Hardware validation of these new libraries is pending. No firmware image, graphics drivers, games, BIOS or game patches are included.
