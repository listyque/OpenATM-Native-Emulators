#!/bin/sh
# The SD pack owns its libraries. Do not mix them with the launcher's EGL or Onion.
set -eu
[ "$#" = 2 ] && [ -f "$2" ] || exit 2
dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=${OPENATM_SD_ROOT:-/mnt/microsd}
id=$1
game=$2
case "$id" in
    SFC|SATELLAVIEW) core=snes9x2005 ;;
    MD|SEGACD|THIRTYTWOX|MS|SG1000|GG) core=picodrive ;;
    FC|FDS) core=fceumm ;;
    GB|GBC|SGB) core=gambatte ;;
    GBA) core=gpsp ;;
    PCE|PCECD) core=mednafen_pce_fast ;;
    FBA|NEOGEO|CPS1|CPS2|CPS3|NEOCD) core=fbneo_new ;;
    ARCADE|Shoot) core=mame2003_plus ;;
    MAME)
        case "$game" in
            */MAME2000/*) core=mame2000 ;;
            *) core=mame2003_plus ;;
        esac ;;
    VB) core=mednafen_vb ;;
    WS) core=mednafen_wswan ;;
    NGP) core=mednafen_ngp ;;
    LYNX) core=handy ;;
    ATARI) core=stella2014 ;;
    ATARI5200|ATARI800)
        case "$game" in */ST/*|*/ATARIST/*) exit 69 ;; esac
        core=atari800 ;;
    ATARI7800) core=prosystem ;;
    COLECO|MSX) core=bluemsx ;;
    INTV) core=freeintv ;;
    ODYSSEY2) core=o2em ;;
    VECTREX) core=vecx ;;
    GW) core=gw ;;
    POKEMINI) core=pokemini ;;
    AMIGA) core=puae2021 ;;
    C64) core=vice_x64 ;;
    SPECTRUM) core=fuse ;;
    CPC) core=cap32 ;;
    DOS) core=dosbox_pure ;;
    SCUMMVM) core=scummvm ;;
    TIC) core=tic80 ;;
    PICO) core=fake08 ;;
    PS) core=pcsx_rearmed ;;
    N64) core=mupen64plus_next ;;
    NDS) core=desmume2015 ;;
    PSP) core=ppsspp ;;
    *) exit 69 ;;
esac
. "$dir/openatm-port-runtime.sh"
openatm_port_init "$dir" lcd
[ "$OPENATM_PORT_DIRECT" != no ] || exit 75
driver=$(openatm_port_sgx_driver "$dir") || exit 75

settings="$root/openatm/config/emulators"
profile="$settings/$id"
saves="$root/openatm/saves/$id"
# On cards mounted read-only the supervisor supplies a CID-specific RAM directory.
if [ -n "${OPENATM_RETRO_CARD_CID:-}" ] && [ -n "${OPENATM_RETRO_DEFERRED_STATE:-}" ]; then
    case "$OPENATM_RETRO_CARD_CID" in *[!0-9a-fA-F]*) exit 2 ;; esac
    ram="/tmp/openatm-emu-$OPENATM_RETRO_CARD_CID"
    if [ ! -d "$ram/config/emulators/$id" ]; then
        mkdir -p "$ram/config/emulators/$id"
        for name in core.opt backend.conf menu.conf; do
            [ ! -f "$profile/$name" ] || cp "$profile/$name" "$ram/config/emulators/$id/"
        done
    fi
    export OPENATM_SAVES_FALLBACK="$saves"
    profile="$ram/config/emulators/$id"
    saves="$ram/saves/$id"
fi
mkdir -p "$profile" "$saves/states"
# Per-platform configuration can select the specialized port or the common frontend.
mode=auto
if [ -r "$profile/backend.conf" ]; then
    mode=$(head -n 1 "$profile/backend.conf" | tr -d '\r')
fi
case "$mode" in
    external) exit 69 ;;
    dsperate) [ "$id" = NDS ] && core=dsperate ;;
    specialized) [ "$id" = PS ] || exit 2 ;;
    auto|common) ;;
    *) exit 2 ;;
esac
if [ "$id" = PS ] && [ "$mode" = specialized ] && [ -f "$dir/pcsx/PCSX-ReARMed.sh" ]; then
    rc=0
    /bin/sh "$dir/pcsx/PCSX-ReARMed.sh" --lcd "$game" || rc=$?
    [ "$rc" = 75 ] || exit "$rc"
fi
library="$dir/cores/${core}_libretro.so"
[ -s "$library" ] && [ -x "$dir/openatm-retro" ] || exit 69
bios="$root/openatm/bios"
[ -d "$bios" ] || bios="$root/onion/BIOS"
case "$core" in
    ppsspp) bios="$dir/psp/system" ;;
    mupen64plus_next|desmume2015|dsperate|fceumm|picodrive|snes9x2005|gpsp|fake08|mame2003_plus) ;;
    *)
        export OPENATM_CORE_COMPAT="$dir/lib/ld-linux-armhf.so.3"
        [ -s "$OPENATM_CORE_COMPAT" ] || exit 69 ;;
esac
if [ ! -f "$profile/core.opt" ] && [ -f "$dir/defaults/$id.opt" ]; then
    cp "$dir/defaults/$id.opt" "$profile/core.opt"
fi
tmp=$(mktemp -d /tmp/openatm-cart.XXXXXX)
if [ "$id" = N64 ]; then
    export OPENATM_N64_ROM_CACHE="$tmp"
    export OPENATM_N64_REUSE_VI=1 OPENATM_N64_ASYNC_AUDIO=1
    export OPENATM_N64_GL_BATCH="${OPENATM_N64_GL_BATCH:-2}"
    export OPENATM_N64_FRAMESKIP="${OPENATM_N64_FRAMESKIP:-0}"
fi
trap 'rm -f "$tmp"/cart.* "$tmp/launch.cfg"; rmdir "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
case "$id" in
    ARCADE|MAME|Shoot|FBA|NEOGEO|CPS1|CPS2|CPS3|NEOCD|DOS|CPC|ATARI800|AMIGA) ;;
    *)
        case "$game" in
            *.[zZ][iI][pP])
                export OPENATM_CART_SOURCE="$game"
                game=$("$dir/unpack-cart" "$id" "$game" "$tmp") || exit 65 ;;
        esac ;;
esac
# Layer new core defaults under existing per-card choices. The last path
# remains the destination for changes made in the OpenATM menu.
if [ "$id" = N64 ]; then
    printf 'core_options_path = "%s"\n' "$dir/defaults/N64.opt" >"$tmp/launch.cfg"
fi
cat >>"$tmp/launch.cfg" <<EOF
system_directory = "$bios"
savefile_directory = "$saves"
savestate_directory = "$saves/states"
core_options_path = "$profile/core.opt"
EOF
export OPENATM_SD_ROOT="$root"
export LD_LIBRARY_PATH="$dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
if [ -z "${ALSA_CONFIG_PATH:-}" ] && [ -r /etc/openatm-alsa.conf ]; then
    export ALSA_CONFIG_PATH=/etc/openatm-alsa.conf
fi
unset OPENATM_MONITOR_GPU_BUSY
"$driver" --fbdev "$dir/openatm-retro" --profile "$profile" --appendconfig "$tmp/launch.cfg" -L "$library" "$game"
