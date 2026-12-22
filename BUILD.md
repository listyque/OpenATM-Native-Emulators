# Build all four cores · Сборка четырёх ядер

**Windows** — установите WSL с дистрибутивом Linux по умолчанию, GNU Make, GCC, tar, gzip, binutils, заголовки GLES2 и Zig 0.15.2 в PATH внутри Linux. Для ZIP нужен Python 3.11+ в Windows. Распакуйте весь репозиторий в обычную папку и запустите **Build-Cores.cmd**. Готовые библиотеки появятся в `out`, архивы и SHA-256 в `downloads`. Скрипт не обращается к приставке. Исходники зависимостей входят в комплект.

**Windows** — set up a default WSL Linux distribution with GNU Make, GCC, tar, gzip, binutils, GLES2 headers and Zig 0.15.2 on the Linux PATH. Install Python 3.11+ on Windows for ZIP packaging. Extract the whole repository and run **Build-Cores.cmd**. Results go to `out` and `downloads`. The build runs offline and leaves your device untouched.

**Linux / WSL** — on Debian or Ubuntu install the prerequisites once, then add Zig 0.15.2 to PATH.

```sh
sudo apt install build-essential binutils libgles-dev python3 gzip tar
zig version
sh build-cores.sh
python3 package-cores.py
```

For another WSL distribution run `Build-Cores.cmd Ubuntu` with its registered name. The optional Linux variable `ZIG_HOME` points to the directory containing zig.

## Source revisions

* OpenATM N64 Native 547355c, JIT only. ATM PSX 3348b51, without patch files.
* [FCEUmm fb919fb](https://github.com/libretro/libretro-fceumm/tree/fb919fb6fa881aaa6279b765d480220579e5c606) — source snapshot. The build adjusts linker syntax and pins the version in the temporary copy. Both builds use RGB565.
* [libchdr 9ccd3a7](https://github.com/rtissera/libchdr/tree/9ccd3a78e239246ee6e1166e1be82ab0ff0dcddb) — unity build including miniz, LZMA and Zstandard.
* [paraLLEl-N64 bf4c214](https://github.com/libretro/parallel-n64/tree/bf4c214e13876b0e2b3c87eb7465712708abbfae) — NEAD files adapted with `n64-native/nead.py`. The source archive includes the adapted C files, headers and license. The frontend supplies GLES2 symbols for the native cores.

The ZIP files update existing installations. To rebuild use the whole [source tree](https://github.com/listyque/OpenATM-Native-Emulators/archive/refs/heads/main.zip). See [installation](INSTALL.md) or [инструкция на русском](INSTALL.ru.md).

## Individual targets

Run from the root of this repository on Linux. The host checks need a C compiler and Make. They exercise the N64 CPU and PSX SPU and build a headless N64 probe without game data.

```sh
make check
```

## ARMv7 shared objects

Use Zig 0.15.2 and ARM-compatible GLES2 headers. For PSX, check out [libchdr](https://github.com/rtissera/libchdr) at `9ccd3a78e239246ee6e1166e1be82ab0ff0dcddb` with its dependencies.

```sh
export SDK_FLAGS="-idirafter /path/to/arm-sdk/usr/include"
make n64
make psx LIBCHDR=/path/to/libchdr
```

Both targets export the libretro entry points. The host frontend must provide the GLES runtime. The N64 target uses the ARM JIT. The ZIP build enables NEAD and omits AOT profiles. To prepare the optional audio sources, set `PARALLEL_N64` to a [paraLLEl-N64](https://github.com/libretro/parallel-n64) checkout containing revision `bf4c214e13876b0e2b3c87eb7465712708abbfae` and run `python3 n64-native/nead.py` from a scratch directory. The script writes the adapted dependency under `nead/`.

The shared frontend and launcher integrations require platform headers, generated menu resources, and system libraries supplied separately. The patch directories target upstream source trees. They are independent of these two Make targets. No ROMs, BIOS, game patches, trained blocks, proprietary SDK files or proprietary drivers are included. Keep the original copyright notices and consult the terms of each upstream component.
