#!/bin/sh
set -eu
dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
session=auto
case "${1:-}" in
    --lcd) session=lcd; shift ;;
    --desktop) session=desktop; shift ;;
esac
. "$dir/openatm-port-runtime.sh"
openatm_port_init "$dir" "$session"
unset N64_DIRECT_CCW
# Use the profile's 4:3 window only on a matching native CCW panel.
if [ "$OPENATM_PORT_SESSION:$OPENATM_PORT_OUTPUT:$OPENATM_PORT_ROTATION" = native:lcd:ccw ] &&
   [ "$OPENATM_PORT_RENDER_WIDTH:$OPENATM_PORT_RENDER_HEIGHT" = 640:480 ] &&
   [ "$OPENATM_PORT_WIDTH" = 480 ] && [ "$OPENATM_PORT_HEIGHT" -ge 640 ]; then
    if { [ "${FORCE_WIDTH:-}" = 640 ] || [ "${FORCE_WIDTH:-}" = 800 ]; } && [ "${N64_LCD_FBO:-0}" = 0 ]; then
        export N64_DIRECT_CCW=1
    fi
fi
export PATH="/opt/openatm/sgx:/mnt/microsd/ports/openatm-runtime:$PATH"
driver=$(openatm_port_sgx_driver "$dir") || exit 75
cart=${1:-"$dir/Fighting Force 64 (USA).z64"}
[ -r "$cart" ] || exit 2
profile=${OPENATM_N64_PROFILE:-${XDG_CONFIG_HOME:-${HOME:-/tmp}/.config}/force-native}
mkdir -p "$profile"
export LD_LIBRARY_PATH="$dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
if [ -z "${ALSA_CONFIG_PATH:-}" ] && [ -r /etc/openatm-alsa.conf ]; then
    export ALSA_CONFIG_PATH=/etc/openatm-alsa.conf
fi
unset OPENATM_MONITOR_GPU_BUSY
export OPENATM_HW_RGB565=${OPENATM_HW_RGB565:-1}
set -- --profile "$profile" -L "$dir/native.so" "$(realpath "$cart")"
if [ "$OPENATM_PORT_SESSION" = desktop ]; then
    exec "$driver" "$dir/openatm-retro" --desktop "$@"
fi
[ "$OPENATM_PORT_DIRECT" != no ] || exit 75
set -- "$dir/openatm-retro" "$@"
# sgx-run selects its own ini. Override it only in the child and only on a
# qualified fbdev layout. Keep the system backend on other outputs.
if [ "${N64_LCD_QUEUE:-1}" = 1 ] && [ "$OPENATM_PORT_FB" = /dev/fb0 ] &&
   [ -r "$dir/lcd-queue.conf" ]; then
    geometry=$(openatm_port_geometry "$OPENATM_PORT_FB")
    while read -r board w h virtual mode; do
        [ "$board" = "$OPENATM_PORT_BOARD" ] && [ "$w $h $virtual" = "$geometry" ] || continue
        case "$mode" in
            staging) ini=powervr-psx.ini; library=libatm-psx-lcd.so ;;
            fifo) ini=powervr-lcd-fifo.ini; library=libpcsx-wsegl-lcd-fifo.so ;;
            *) continue ;;
        esac
        [ -r "$dir/lib/$ini" ] && [ -r "$dir/lib/$library" ] || break
        set -- sh -c '
            export XGB35_PVR_INI="$1"
            if [ "$2" = fifo ]; then
                export OG_SGX_ASYNC_LCD=1
                if [ -n "${N64_BENCH_WARMUP:-}" ]; then export OG_SGX_PROFILE=1; fi
            elif [ -n "${N64_BENCH_WARMUP:-}" ]; then
                export ATM_PSX_BENCH=1
            fi
            shift 2
            exec "$@"
        ' sh "$dir/lib/$ini" "$mode" "$@"
        break
    done < "$dir/lcd-queue.conf"
fi
exec "$driver" --fbdev "$@"
