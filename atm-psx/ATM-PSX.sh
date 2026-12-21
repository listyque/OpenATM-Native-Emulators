#!/bin/sh
set -eu
dir=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
entry=auto
case "${1:-}" in
    --lcd) entry=lcd; shift;;
    --desktop) entry=desktop; shift;;
esac
[ "$#" = 1 ] && [ -f "$1" ] || { echo "usage: ATM-PSX.sh [--lcd|--desktop] IMAGE" >&2; exit 2; }
. "$dir/openatm-port-runtime.sh"
openatm_port_init "$dir" "$entry"
export PATH="/opt/openatm/sgx:/mnt/microsd/ports/openatm-runtime:$PATH"
driver=$(openatm_port_sgx_driver "$dir") || exit 75
profile=${ATM_PSX_PROFILE:-${XDG_CONFIG_HOME:-${HOME:-/tmp}/.config}/atm-psx}
export ATM_CACHE="$profile/cache"
mkdir -p "$ATM_CACHE"
export LD_LIBRARY_PATH="$dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
unset OPENATM_MONITOR_GPU_BUSY
export OPENATM_RETRO_PCM_NONBLOCK=1
if [ -z "${ALSA_CONFIG_PATH:-}" ] && [ -r /etc/openatm-alsa.conf ]; then
    export ALSA_CONFIG_PATH=/etc/openatm-alsa.conf
fi
set -- --profile "$profile" -L "$dir/atm-psx.so" "$(realpath "$1")"
if [ "$OPENATM_PORT_SESSION" = desktop ]; then
    exec "$driver" "$dir/openatm-retro" --desktop "$@"
fi
[ "$OPENATM_PORT_DIRECT" != no ] || exit 75
set -- "$dir/openatm-retro" "$@"
# The FIFO needs separate scanout, pending and render pages. The SGX
# wrapper selects its own configuration, so set the override inside it.
if [ "${ATM_PSX_FIFO:-1}" = 1 ] && [ "$OPENATM_PORT_BOARD" = project-x ] &&
   [ "$OPENATM_PORT_FB" = /dev/fb0 ] && [ -r "$dir/lib/powervr-lcd-fifo.ini" ] &&
   [ -r "$dir/lib/libpcsx-wsegl-lcd-fifo.so" ]; then
    case "$(openatm_port_geometry "$OPENATM_PORT_FB")" in
        '480 800 2400'|'480 800 3200')
            set -- sh -c '
                export XGB35_PVR_INI="$1/lib/powervr-lcd-fifo.ini" OG_SGX_ASYNC_LCD=1
                shift
                exec "$@"
            ' sh "$dir" "$@"
            ;;
    esac
fi
if [ "${ATM_PSX_FIFO:-1}" = 1 ] && [ "$OPENATM_PORT_BOARD" = xgb35 ] &&
   [ "$OPENATM_PORT_FB" = /dev/fb0 ] && [ -r "$dir/lib/powervr-psx.ini" ] &&
   [ -r "$dir/lib/libatm-psx-lcd.so" ] &&
   [ "$(openatm_port_geometry "$OPENATM_PORT_FB")" = '320 480 960' ]; then
    set -- sh -c '
        export XGB35_PVR_INI="$1/lib/powervr-psx.ini"
        shift
        exec "$@"
    ' sh "$dir" "$@"
fi
exec "$driver" --fbdev "$@"
