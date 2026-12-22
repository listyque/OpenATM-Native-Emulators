#!/bin/sh
# Build from the bundled source snapshots only. No SD card or device access.
set -eu
if [ -n "${ZIG_HOME:-}" ]; then export PATH="$ZIG_HOME:$PATH"; fi
cd "$(dirname "$0")"
for tool in cc make tar sha256sum readelf; do
    command -v "$tool" >/dev/null || { echo "Missing $tool (see BUILD.md)"; exit 1; }
done
test -f /usr/include/GLES2/gl2.h || { echo "Install libgles-dev"; exit 1; }
test "$(zig version 2>/dev/null || true)" = 0.15.2 || {
    echo "Install Zig 0.15.2 in PATH (see BUILD.md)"; exit 1;
}
(cd sources && sha256sum -c SHA256SUMS)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/chd" "$work/fc"
tar -xzf sources/libchdr.tar.gz -C "$work/chd"
tar -xzf sources/fceumm.tar.gz -C "$work/fc"
make check OUT="$work/out"
mkdir "$work/nead"
tar -xzf sources/nead.tar.gz -C "$work/nead"
ref="$work/nead/mupen64plus-rsp-hle/src"
arm="-target arm-linux.3.10-musleabihf -mcpu=cortex_a5+neon+vfp4"
for f in n64-native/nead.c "$ref"/alist.c "$ref"/alist_nead.c "$ref"/audio.c "$ref"/hle_memory.c "$ref"/resample_hq.c; do
    zig cc $arm -marm -fPIC -O3 -std=gnu11 -ffp-contract=off -fno-sanitize=all -fno-math-errno \
        -fwrapv -fno-strict-aliasing -fvisibility=hidden -In64-native -I"$ref" -I"$work/nead/libretro-common/include" \
        -c "$f" -o "$work/nead/$(basename "$f").o"
done
make -j2 n64 psx NEAD_FLAGS="-DNEAD $work/nead/*.o" ARM_CC="zig cc -s -target arm-linux.3.10-musleabihf" \
    LIBCHDR="$work/chd" OUT="$work/out" SDK_FLAGS="-idirafter /usr/include"
# FCEUmm uses the GNU ld spelling unsupported by lld.
sed -i 's/^GIT_VERSION :=.*/GIT_VERSION := " fb919fb"/;s/-Wl,-no-undefined/-Wl,--no-undefined/g' "$work/fc/Makefile.libretro"
for abi in musl gnu; do
    cp -R "$work/fc" "$work/$abi"
    target="arm-linux.3.10-musleabihf"
    if [ "$abi" = gnu ]; then target="arm-linux.3.10-gnueabihf.2.17"; fi
    cc="zig cc -target $target -mcpu=cortex_a5+neon+vfp4 -s -Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types"
    make -s -C "$work/$abi" -j4 platform=unix WANT_32BPP=0 HAVE_HDPACK=0 CC="$cc" AR="zig ar"
    cp "$work/$abi/fceumm_libretro.so" "$work/out/fceumm-$abi.so"
done
for core in "$work"/out/*.so; do
    readelf -h "$core" | grep -q 'hard-float ABI'
    readelf --dyn-syms -W "$core" | grep -q ' retro_run$'
done
mkdir -p out
cp "$work"/out/*.so out/
(cd out && sha256sum native.so atm-psx.so fceumm-musl.so fceumm-gnu.so > SHA256SUMS)
echo "OK - four cores and SHA256SUMS in out/"

case "${1:-}" in done-[0-9]*-[0-9]*) case "$1" in *[!0-9done-]*) exit 2;; esac; touch "out/$1";; esac
