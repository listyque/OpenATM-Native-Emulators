![Native Emulators](cover.png)

**EN** · [Русский](README.ru.md)

[OpenATM](https://github.com/listyque/OpenATM)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Native Emulators](https://github.com/listyque/OpenATM-Native-Emulators)　 · 　[Game Ports](https://github.com/listyque/OpenATM-Game-Ports)

---

# OpenATM Native Emulators

A collection of emulator ports for OpenATM handhelds. The table tracks development and hardware tests. Downloadable builds are listed separately in Releases.

| Project | System | Current focus |
| --- | --- | --- |
| **ATM PSX** | PlayStation | ARMv7 recompiler and SGX rendering |
| **N64 Native** | Nintendo 64 | Hardware testing on both handhelds |
| **ATM PSP** | PlayStation Portable | Experimental ARMv7 execution and graphics |
| **ATM GC** | GameCube | Experimental PowerPC translation |

## Source code

| Component | Source snapshot | Scope |
| --- | --- | --- |
| [N64 Native](n64-native/) | 547355c | MIPS interpreter, ARM JIT, static translator, audio and SGX renderer |
| [ATM PSX](atm-psx/) | 9785218 | CPU, GTE, SPU, CD, renderer and LCD queue |
| [OpenATM Retro](frontend/) | a8b53d11 | Shared frontend integration |
| [PCSX-ReARMed](pcsx-rearmed/) · [Nintendo DS](nds/) | 781f0b37 · 00829f58 | Port patches |
| [ParaLLEl N64](n64/) · [PPSSPP](psp/) | 7b340947 · 84fd67f | Port patches |

See [Build notes](BUILD.md) for the ROM-free checks and ARM core targets. ATM PSP and ATM GC are still experimental. The PPSSPP patches are for a separate port.

## On the handheld · Nintendo 64

Frames presented per second in short gameplay samples. Both consoles ran with audio, frame skipping off and motion interpolation off.

| Scene | XGB35 · 480 × 360 | Project X · 800 × 480 |
| --- | ---: | ---: |
| Super Mario 64 · Castle grounds | **60.02** | **60.11** |
| Mario Kart 64 · Race | **60.02** | **60.02** |
| Ocarina of Time · Kokiri Forest | **54.04** | **49.06** |

On Project X, switching Kokiri Forest to 480 × 360 raised the result to **53.48 FPS**.

<details>
<summary>How to read these numbers</summary>

Each sample covers 180 video interrupts after a recorded input sequence. Mario 64 and Mario Kart use UN64 60 FPS patches. Zelda uses the OoT-HFR patch. Results apply only to these scenes and patched game versions. They do not predict performance across a full playthrough or on unmodified cartridges.

</details>

## Reporting compatibility

Include your device, emulator version, game region, patch status, resolution and the shortest steps that reproduce the issue. Keep ROMs, BIOS files and personal saves out of reports.

## Downloads

The [Releases](https://github.com/listyque/OpenATM-Native-Emulators/releases) page is reserved for public packages. No files have been released here yet.
