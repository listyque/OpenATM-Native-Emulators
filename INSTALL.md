**English** · [Русский](INSTALL.ru.md)

# 35 cores · 52 systems

**[35 cores · 52 systems · Project X](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-35-project-x.zip)**　·　**[35 cores · 52 systems · XGB35](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-35-xgb35.zip)**

After installing [OpenATM SD Preview 1](https://github.com/listyque/OpenATM/blob/main/install/README.md#sd-preview), extract **one** full ZIP for your model to the root of the card. Merge directories and replace matching package files. This restores the Preview 1 cores and creates game folders. Back up any custom core updates first.

| Sega / Nintendo | SD folder |
|---|---|
| Mega Drive / Genesis | `Roms/MD/` |
| Super Nintendo / SNES | `Roms/SFC/` |
| Master System | `Roms/MS/` |
| Game Gear | `Roms/GG/` |
| SG-1000 | `Roms/SG1000/` |
| Sega CD | `Roms/SEGACD/` |
| 32X | `Roms/THIRTYTWOX/` |

Look for **Mega Drive** and **Super Nintendo** in the launcher. Place games directly in their folders. If empty platforms are hidden, add games and restart the launcher. The mini packs below require the Preview 1 runtime. No games or retail BIOS files included.

[Sega · PicoDrive](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-Sega.zip)　·　[SNES · Snes9x 2005](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-SNES.zip)　·　[SHA-256](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/SHA256SUMS)

## ARMv7 core updates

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


## System index

All 52 launch routes and 35 ARM core probes were checked. Extensions reflect launcher filters. Actual support depends on the core, game and BIOS.

| Platform | ROM folder | Core | File extensions |
|---|---|---|---|
| Super Nintendo | `Roms/SFC/` | snes9x2005 | sfc smc fig |
| Mega Drive | `Roms/MD/` | picodrive | md gen smd bin |
| PlayStation | `Roms/PS/` | pcsx_rearmed | cue chd pbp m3u iso ccd |
| NES / Famicom | `Roms/FC/` | fceumm | nes unf unif |
| Famicom Disk System | `Roms/FDS/` | fceumm | fds qd |
| Nintendo 64 | `Roms/N64/` | mupen64plus_next | n64 v64 z64 |
| Satellaview | `Roms/SATELLAVIEW/` | snes9x2005 | bs sfc smc |
| Super Game Boy | `Roms/SGB/` | gambatte | gb gbc sgb |
| Master System | `Roms/MS/` | picodrive | sms bin |
| SG-1000 | `Roms/SG1000/` | picodrive | sg sg1 bin |
| Sega CD | `Roms/SEGACD/` | picodrive | cue chd iso m3u |
| Sega 32X | `Roms/THIRTYTWOX/` | picodrive | 32x bin |
| PC Engine | `Roms/PCE/` | mednafen_pce_fast | pce sgx bin |
| PC Engine CD | `Roms/PCECD/` | mednafen_pce_fast | cue chd iso m3u |
| Atari 2600 | `Roms/ATARI/` | stella2014 | a26 bin |
| Atari 5200 | `Roms/ATARI5200/` | atari800 | a52 bin car |
| Atari 7800 | `Roms/ATARI7800/` | prosystem | a78 bin |
| ColecoVision | `Roms/COLECO/` | bluemsx | col rom bin |
| Intellivision | `Roms/INTV/` | freeintv | int bin rom |
| Vectrex | `Roms/VECTREX/` | vecx | vec bin |
| Odyssey2 | `Roms/ODYSSEY2/` | o2em | bin rom |
| Game Boy | `Roms/GB/` | gambatte | gb dmg |
| Game Boy Color | `Roms/GBC/` | gambatte | gb gbc |
| Game Boy Advance | `Roms/GBA/` | gpsp | gba agb |
| Nintendo DS | `Roms/NDS/` | desmume2015 | nds |
| Game & Watch | `Roms/GW/` | gw | mgw |
| Virtual Boy | `Roms/VB/` | mednafen_vb | vb vboy |
| Game Gear | `Roms/GG/` | picodrive | gg sms |
| Neo Geo Pocket | `Roms/NGP/` | mednafen_ngp | ngp ngc npc |
| WonderSwan | `Roms/WS/` | mednafen_wswan | ws wsc pc2 |
| Atari Lynx | `Roms/LYNX/` | handy | lnx lyx o |
| Pokémon Mini | `Roms/POKEMINI/` | pokemini | min |
| PlayStation Portable | `Roms/PSP/` | ppsspp | iso cso pbp chd |
| Arcade | `Roms/ARCADE/` | mame2003_plus |  |
| MAME | `Roms/MAME/` | mame2003_plus | chd |
| FinalBurn | `Roms/FBA/` | fbneo_new |  |
| Capcom CPS-1 | `Roms/CPS1/` | fbneo_new |  |
| Capcom CPS-2 | `Roms/CPS2/` | fbneo_new |  |
| Capcom CPS-3 | `Roms/CPS3/` | fbneo_new | chd |
| Neo Geo | `Roms/NEOGEO/` | fbneo_new |  |
| Neo Geo CD | `Roms/NEOCD/` | fbneo_new | cue chd iso m3u |
| Arcade Shooters | `Roms/Shoot/` | mame2003_plus |  |
| MS-DOS | `Roms/DOS/` | dosbox_pure | exe com bat dosz conf |
| MSX | `Roms/MSX/` | bluemsx | rom dsk cas mx1 mx2 |
| Commodore 64 | `Roms/C64/` | vice_x64 | d64 t64 tap prg crt g64 |
| Amiga | `Roms/AMIGA/` | puae2021 | adf hdf lha ipf m3u |
| ZX Spectrum | `Roms/SPECTRUM/` | fuse | tap tzx z80 sna szx |
| Amstrad CPC | `Roms/CPC/` | cap32 | dsk cdt sna |
| Atari 8-bit | `Roms/ATARI800/` | atari800 | atr xex atx |
| PICO-8 | `Roms/PICO/` | fake08 | p8 png |
| TIC-80 | `Roms/TIC/` | tic80 | tic |
| ScummVM | `Roms/SCUMMVM/` | scummvm | scummvm |
