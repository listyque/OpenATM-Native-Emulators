#!/bin/sh
set -eu
dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
export LD_LIBRARY_PATH="$dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
entry=auto
case "${1:-}" in
    --lcd) entry=lcd; shift ;;
    --desktop) entry=desktop; shift ;;
    --version) exec "$dir/retroarch-openatm" --version ;;
esac
if [ "$#" -gt 1 ] || { [ "$#" = 1 ] && [ ! -f "$1" ]; }; then
    printf 'Usage: %s [--lcd|--desktop] [ROM.nds]\n' "$0" >&2
    exit 2
fi

. "$dir/openatm-port-runtime.sh"
openatm_port_init "$dir" "$entry"
export PATH="/opt/openatm/sgx:$PATH"
if ! driver=$(openatm_port_sgx_driver "$dir"); then
    printf 'NDS: PowerVR SGX is unavailable on %s\n' "$OPENATM_PORT_BOARD" >&2
    exit 75
fi

profile=${OPENATM_NDS_PROFILE:-${XDG_CONFIG_HOME:-$HOME/.config}/openatm-nds}
mkdir -p "$profile/autoconfig/udev" "$profile/remaps"
profile=$(realpath "$profile")
export XDG_CONFIG_HOME="$profile"
[ -f "$profile/retroarch.cfg" ] || cp "$dir/retroarch.cfg" "$profile/retroarch.cfg"
[ -f "$profile/core.opt" ] || cp "$dir/core.opt" "$profile/core.opt"
case "$OPENATM_PORT_INPUT_PROFILE" in
    xgb35|project-x)
        pad="$profile/autoconfig/udev/atc2603c-adckeypad.cfg"
        old_default=1ee1984b82bfdd6fede349aee9dd0e49b95dbc65f56bf90dc85470447ca55238
        if [ ! -f "$pad" ] || [ "$(sha256sum "$pad" | cut -d ' ' -f 1)" = "$old_default" ]; then
            cp "$dir/atc2603c-adckeypad.cfg" "$pad"
        fi
        ;;
esac
launch=$(mktemp)
trap 'rm -f -- "$launch"' EXIT

context=egl_x
rotation=0
if [ "$OPENATM_PORT_SESSION" = native ]; then
    if [ "$OPENATM_PORT_DIRECT" = no ]; then
        printf 'NDS: SGX direct output is unavailable on %s\n' "$OPENATM_PORT_BOARD" >&2
        exit 75
    fi
    context=openatm_sgx
    case "$OPENATM_PORT_ROTATION" in
        cw) rotation=3 ;;
        ccw) rotation=1 ;;
    esac
fi
cat >"$launch" <<EOF
video_driver = "gl"
video_context_driver = "$context"
video_rotation = "$rotation"
rgui_show_start_screen = "false"
joypad_autoconfig_dir = "$profile/autoconfig"
input_remapping_directory = "$profile/remaps"
rgui_config_directory = "$profile"
global_core_options = "true"
core_options_path = "$profile/core.opt"
savefile_directory = "$profile"
savestate_directory = "$profile"
EOF

unset OPENATM_MONITOR_GPU_BUSY
if [ "$#" = 0 ]; then
    set -- --menu
fi
if [ "${OPENATM_NDS_TEST_FRAMES:-}" ]; then
    set -- "--max-frames=$OPENATM_NDS_TEST_FRAMES" --verbose "$@"
    if [ "${OPENATM_NDS_TEST_SCREENSHOT:-}" ]; then
        set -- --max-frames-ss "--max-frames-ss-path=$OPENATM_NDS_TEST_SCREENSHOT" "$@"
    fi
fi
set -- "$dir/retroarch-openatm" --config "$profile/retroarch.cfg" --appendconfig "$launch" \
    -L "$dir/desmume2015_libretro.so" "$@"
if [ "$context" = openatm_sgx ]; then
    if [ "${OPENATM_NDS_TEST_FIFO_DIR:-}" ]; then
        [ "$OPENATM_PORT_BOARD" = project-x ] || exit 75
        case "$(openatm_port_geometry "$OPENATM_PORT_FB")" in
            '480 800 2400'|'480 800 3200') ;;
            *) exit 75 ;;
        esac
        set -- sh -c '
            export LD_LIBRARY_PATH="$1${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
            export XGB35_PVR_INI="$1/powervr-lcd-fifo.ini" OG_SGX_ASYNC_LCD=1 OG_SGX_PROFILE=1
            shift
            exec "$@"
        ' sh "$OPENATM_NDS_TEST_FIFO_DIR" "$@"
    fi
    set -- "$driver" --fbdev "$@"
else
    set -- "$driver" "$@"
fi
"$@"
