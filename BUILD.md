# Building the emulator cores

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

Both targets export the libretro entry points. The host frontend must provide the GLES runtime. The N64 target uses the ARM JIT. Device packages additionally use generated AOT profiles and the NEAD audio library. To prepare the optional audio sources, set `PARALLEL_N64` to a [paraLLEl-N64](https://github.com/libretro/parallel-n64) checkout containing revision `bf4c214e13876b0e2b3c87eb7465712708abbfae` and run `python3 n64-native/nead.py` from a scratch directory. The script writes the adapted dependency under `nead/`.

The shared frontend and launcher integrations require platform headers, generated menu resources, and system libraries supplied separately. The patch directories target upstream source trees. They are independent of these two Make targets. No ROMs, BIOS, game patches, trained blocks, proprietary SDK files or installable packages are included. Keep the original copyright notices and consult the terms of each upstream component.
