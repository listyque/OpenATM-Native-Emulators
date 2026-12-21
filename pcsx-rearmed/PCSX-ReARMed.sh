#!/bin/sh
set -eu
dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

if [ "${1:-}" = --headless-test ]; then
    [ "$#" = 3 ] || exit 2
    unset PCSX_GPU_PLUGIN
    scratch=$(mktemp -d)
    trap 'rmdir "$scratch" 2>/dev/null || :' EXIT
    PCSX_TEST_DIRECTORY=$scratch PCSX_HEADLESS_FRAMES=$2 \
        "$dir/pcsx-openatm" "$dir/pcsx_rearmed_libretro.so" "$3"
    exit
fi

entry=auto
unset PCSX_HEADLESS_FRAMES PCSX_SOFTWARE_LCD PCSX_SOFTWARE_INTERACTIVE
case "${1:-}" in
    --lcd) entry=lcd; shift ;;
    --desktop) entry=desktop; shift ;;
esac
cli_backend=auto
case "${1:-}" in
    --opencl) cli_backend=opencl; unset PCSX_GPU_PLUGIN; shift ;;
    --software)
        [ "$entry" = lcd ] && [ "${2:-}" = --benchmark ] || exit 2
        cli_backend=software
        unset PCSX_GPU_PLUGIN
        export PCSX_SOFTWARE_LCD=1 PCSX_TEST_TRACE=1
        shift ;;
    *) export PCSX_GPU_PLUGIN="$dir/pcsx_gpu_sgx.so" ;;
esac
is_bench=0
if [ "${1:-}" = --profile ]; then
    export PCSX_PROFILE=1 OPENATM_MONITOR_LOG=1
    shift
fi
if [ "${1:-}" = --benchmark ]; then
    [ "$#" = 3 ] || exit 2
    is_bench=1
    export PCSX_PROFILE=1 OPENATM_MONITOR_LOG=1 PCSX_BENCH_FRAMES=$2
    shift 2
fi

if [ "$is_bench" = 1 ]; then
    [ "$#" = 1 ] && [ -f "$1" ] || {
        echo "Usage: $0 [--lcd|--desktop] [--opencl] [--profile|--benchmark ticks] <PS1 content>" >&2
        exit 2
    }
fi

if [ "$#" -gt 1 ]; then
    echo "Usage: $0 [--lcd|--desktop] [--opencl] [--profile|--benchmark ticks] [PS1 content]" >&2
    exit 2
fi
rom=${1:-}
if [ -n "$rom" ]; then
    [ -f "$rom" ] || { echo "PCSX ReARMed: ROM not found: $rom" >&2; exit 2; }
    case "$rom" in /*) ;; *) rom="$PWD/$rom" ;; esac
fi

. "$dir/openatm-port-runtime.sh"
openatm_port_init "$dir" "$entry"
if [ "$OPENATM_PORT_DIRECT" = no ] || ! driver=$(openatm_port_sgx_driver "$dir"); then
    echo "PCSX ReARMed: SGX scanout is unavailable on $OPENATM_PORT_BOARD ($OPENATM_PORT_OUTPUT)." >&2
    exit 75
fi

if [ "$is_bench" = 1 ]; then
    set -- "$dir/pcsx-openatm" "$dir/pcsx_rearmed_libretro.so" "$rom"
    if [ "${PCSX_GPU_PLUGIN:-}" ] && [ "$OPENATM_PORT_BOARD" = project-x ] && [ "$OPENATM_PORT_FB" = /dev/fb0 ]; then
        case "${PCSX_LCD_FIFO:-0}:$(openatm_port_geometry "$OPENATM_PORT_FB")" in
            1:'480 800 2400'|1:'480 800 3200')
                [ -r "$dir/libpcsx-wsegl-lcd-fifo.so" ] && [ -r "$dir/powervr-lcd-fifo.ini" ] || exit 75
                lcd_ini=powervr-lcd-fifo.ini ;;
            *:'480 800 2400')
                if [ -r "$dir/libopengorky-wsegl-lcd-fence.so" ] && [ -r "$dir/powervr-lcd-fence.ini" ]; then
                    lcd_ini=powervr-lcd-fence.ini
                fi ;;
        esac
    fi
    if [ "${lcd_ini:-}" ]; then
        set -- sh -c '
            export LD_LIBRARY_PATH="$1${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
            export XGB35_PVR_INI="$1/$2" OG_SGX_ASYNC_LCD=1
            shift 2
            exec "$@"
        ' sh "$dir" "$lcd_ini" "$@"
    fi
    set -- "$driver" --fbdev "$@"
    if [ "$OPENATM_PORT_SESSION" = native ]; then
        exec "$@"
    fi
    xorg=$(pidof Xorg) || exit 75
    child=
    restore_desktop() {
        kill -CONT $xorg 2>/dev/null || return 0
        if command -v xrefresh >/dev/null 2>&1; then
            DISPLAY="${DISPLAY:-:0}" timeout 3 xrefresh >/dev/null 2>&1 || :
        fi
    }
    stop_game() { [ -z "$child" ] || kill -TERM "$child" 2>/dev/null || :; }
    trap restore_desktop EXIT
    trap stop_game HUP INT TERM
    kill -STOP $xorg
    "$@" <&0 &
    child=$!
    result=0
    wait "$child" || result=$?
    if kill -0 "$child" 2>/dev/null; then wait "$child" || result=$?; fi
    exit "$result"
fi

# Interactive playback & picker path
drv_dir=$(dirname -- "$driver")
base_ld=${LD_LIBRARY_PATH:-}
restore_sd_ro=no
sd_ro_flags=
if [ "$OPENATM_PORT_SESSION" = native ] || [ "$OPENATM_PORT_OUTPUT" = lcd ] || [ "$OPENATM_PORT_OUTPUT" = hdmi ]; then
    sd_ro_flags=$(awk '$1 ~ /^\/dev\/mmcblk0(p1)?$/ && $2=="/mnt/microsd" && $3=="vfat" {print $4}' /proc/mounts 2>/dev/null || :)
    case "$sd_ro_flags" in
        ro,*) if [ "$(cat /sys/block/mmcblk0/ro 2>/dev/null || :)" != 1 ] &&
                    mount -o "remount,rw${sd_ro_flags#ro}" /mnt/microsd 2>/dev/null; then
                  restore_sd_ro=yes
              fi ;;
    esac
fi
restore_sd() {
    if [ "$restore_sd_ro" = yes ]; then
        sync
        mount -o "remount,$sd_ro_flags" /mnt/microsd 2>/dev/null || :
    fi
}

gpu_clock_boosted=no
orig_gpu_mhz=
orig_openatm_gpu=
orig_openatm_gpu_present=no

ensure_project_x_gpu_360() {
    [ "$OPENATM_PORT_BOARD" = project-x ] || return 0
    [ "$renderer" = sgx ] || return 0
    [ "$gpu_clock_boosted" = no ] || return 0
    clock_sys=/sys/module/pvrsrvkm_sgx540_130/parameters/gpu_mhz
    cur_mhz=$(cat "$clock_sys" 2>/dev/null || :)
    if [ -z "$cur_mhz" ]; then
        "$driver" --init >/dev/null 2>&1 || return 0
        cur_mhz=$(cat "$clock_sys" 2>/dev/null || :)
    fi
    [ "$cur_mhz" != 360 ] || return 0
    orig_gpu_mhz=${cur_mhz:-120}
    if [ -f /tmp/openatm-gpu ]; then
        orig_openatm_gpu_present=yes
        orig_openatm_gpu=$(cat /tmp/openatm-gpu 2>/dev/null || :)
    fi
    if "$driver" --stop >/dev/null 2>&1; then
        printf '360\n' >/tmp/openatm-gpu
        if "$driver" --init >/dev/null 2>&1; then
            gpu_clock_boosted=yes
            i=0
            while [ ! -c /dev/pvrsrvkm ] && [ "$i" -lt 20 ]; do
                usleep 50000 2>/dev/null || sleep 1
                i=$((i + 1))
            done
        else
            if [ "$orig_openatm_gpu_present" = yes ]; then
                printf '%s\n' "$orig_openatm_gpu" >/tmp/openatm-gpu
            else
                rm -f /tmp/openatm-gpu
            fi
            "$driver" --init >/dev/null 2>&1 || :
        fi
    fi
}

restore_project_x_gpu() {
    [ "$gpu_clock_boosted" = yes ] || return 0
    gpu_clock_boosted=no
    "$driver" --stop >/dev/null 2>&1 || :
    printf '%s\n' "${orig_gpu_mhz:-120}" >/tmp/openatm-gpu
    "$driver" --init >/dev/null 2>&1 || :
    if [ "$orig_openatm_gpu_present" = yes ]; then
        printf '%s\n' "$orig_openatm_gpu" >/tmp/openatm-gpu
    else
        rm -f /tmp/openatm-gpu
    fi
}

restore_pcm_prealloc() {
    [ -n "$orig_pcm_prealloc" ] || return 0
    printf '%s\n' "$orig_pcm_prealloc" >"$pcm_prealloc_file" 2>/dev/null || :
    orig_pcm_prealloc=
}

pcm_prealloc_file=/proc/asound/card0/pcm0p/sub0/prealloc
orig_pcm_prealloc=

boost_pcm_prealloc() {
    [ -z "$orig_pcm_prealloc" ] || return 0
    [ -w "$pcm_prealloc_file" ] || return 0
    cur_pre=$(cat "$pcm_prealloc_file" 2>/dev/null || :)
    case "$cur_pre" in
        ''|*[!0-9]*) return 0 ;;
    esac
    if [ "$cur_pre" -lt 64 ] && printf '64\n' >"$pcm_prealloc_file" 2>/dev/null; then
        orig_pcm_prealloc=$cur_pre
    fi
}

cleanup_native() {
    restore_pcm_prealloc
    restore_project_x_gpu
    restore_sd
}

load_interactive_env() {
    renderer=sgx
    [ "$cli_backend" = opencl ] && renderer=opencl
    res=640
    sync=0
    monitor=0
    tex_filter=0
    msaa=0
    pgxp=1
    fps60=1
    saw_sync=0
    cfg=
    for c in /tmp/pcsx-sgx.cfg /mnt/sd/onion/pcsx-sgx.cfg /mnt/microsd/onion/pcsx-sgx.cfg; do
        [ -r "$c" ] && { cfg=$c; break; }
    done
    if [ -n "$cfg" ]; then
        while IFS='=' read -r k v; do
            case "$k" in
                renderer)
                    if [ "$cli_backend" = auto ]; then
                        case "$v" in
                            software) renderer=software ;;
                            opencl) renderer=opencl ;;
                            *) renderer=sgx ;;
                        esac
                    fi ;;
                res) res=$v ;;
                sync) sync=$v; saw_sync=1 ;;
                uncap) [ "$saw_sync" = 0 ] && [ "$v" = 1 ] && sync=2 ;;
                monitor) monitor=$v ;;
                filter) tex_filter=$v ;;
                msaa) msaa=$v ;;
                pgxp) pgxp=$v ;;
                fps60) fps60=$v ;;
            esac
        done <"$cfg"
    fi

    unset PCSX_GPU_PLUGIN PCSX_MULTI_TEXTURE PCSX_TEXTURE_UNITS PCSX_MULTI_WHITE
    unset PCSX_CLIENT_INDICES PCSX_COMPACT_SPANS PCSX_SHARED_ATLAS PCSX_ATLAS_SYNC_DELAY
    unset PCSX_ATLAS_1024 PCSX_ATLAS_MEDIUMP PCSX_ATLAS_RING PCSX_ADAPTIVE_SHADERS PCSX_DEFER_BLEND
    unset PCSX_TEX16 PCSX_TEX_NEAREST PCSX_MSAA PCSX_PGXP PCSX_DIRECT_FB PCSX_ASYNC_GP1 PCSX_PIN_GLES
    unset PCSX_RENDER_320 PCSX_UNCAP PCSX_ASYNC_ENDFRAME PCSX_SOFTWARE_INTERACTIVE
    unset XGB35_PVR_INI OG_SGX_ASYNC_LCD

    export PCSX_GPU_WORKER=1 PCSX_QUEUE_INLINE=1 PCSX_QUEUE_FUSED_BIND=1 PCSX_COMPACT_VERTICES=1
    export PCSX_HANDOFF=1 PCSX_WIDE_HANDOFF=1 PCSX_WIDE_RETIRE=1 PCSX_REUSE_DISPLAY=1
    export PCSX_FAST_GP0=1 PCSX_SIMD_PREP=1 PCSX_CULL_INVISIBLE=1 PCSX_GP0_WORKER=1
    export PCSX_RELAX_GP1=1 PCSX_CLUT_CACHE=1 PCSX_LEAN_GP0=1 PCSX_TEXTURE_LOOKUP=1
    export PCSX_ADAPTIVE_QUEUE=1 PCSX_COALESCE=1 PCSX_GP0_BATCH=1 PCSX_PRESENT_OVERLAP=1
    export PCSX_HSR_MIN_VERTS=256 PCSX_STRETCH=1 PCSX_PCM_PUMP=1 PCSX_LCD_FIFO=1
    export PCSX_PIN_GLES=1 PCSX_TEX16=1
    export PCSX_SPLIT_ALPHA=${PCSX_SPLIT_ALPHA:-1} PCSX_Z_LAYERS=${PCSX_Z_LAYERS:-1} PCSX_ASYNC_ENDFRAME=1 PCSX_ASYNC_GP1=1
    export OPENATM_MONITOR_HWPERF=1 OPENATM_MONITOR="$monitor" PCSX_FPS60="$fps60"
    export LD_LIBRARY_PATH="$dir:$drv_dir/lib:/opt/openatm/sgx${base_ld:+:$base_ld}"
    [ "$res" = 320 ] && export PCSX_RENDER_320=1
    [ "$sync" = 2 ] && export PCSX_UNCAP=1

    case "$renderer" in
        opencl)
            ;;
        software)
            export PCSX_SOFTWARE_INTERACTIVE=1 ;;
        sgx|*)
            export PCSX_GPU_PLUGIN="$dir/pcsx_gpu_sgx.so"
            export PCSX_SHARED_ATLAS=1 PCSX_ATLAS_1024=1 PCSX_ATLAS_MEDIUMP=1
            export PCSX_ATLAS_RING=2 PCSX_ATLAS_SYNC_DELAY=0
            export PCSX_MULTI_TEXTURE=1 PCSX_TEXTURE_UNITS=2 PCSX_MULTI_WHITE=1
            export PCSX_ADAPTIVE_SHADERS=1 PCSX_DEFER_BLEND=1 PCSX_CLIENT_INDICES=1 PCSX_COMPACT_SPANS=1
            if [ "$tex_filter" = 0 ]; then export PCSX_TEX_NEAREST=1; fi
            case "$msaa" in 2|4) export PCSX_MSAA="$msaa" ;; esac
            if [ "$pgxp" != 0 ]; then export PCSX_PGXP=1; fi ;;
    esac
}

run_interactive_loop() {
    while :; do
        load_interactive_env
        if [ -z "$rom" ]; then
            unset PCSX_GPU_PLUGIN
            rc=0
            "$dir/pcsx-openatm" "$dir/pcsx_rearmed_libretro.so" --picker <&0 || rc=$?
        else
            ensure_project_x_gpu_360
            boost_pcm_prealloc
            lcd_ini=
            if [ "${PCSX_GPU_PLUGIN:-}" ] && [ "$OPENATM_PORT_BOARD" = project-x ] && [ "$OPENATM_PORT_FB" = /dev/fb0 ]; then
                case "$(openatm_port_geometry "$OPENATM_PORT_FB")" in
                    '480 800 2400'|'480 800 3200')
                        [ -r "$dir/libpcsx-wsegl-lcd-fifo.so" ] && [ -r "$dir/powervr-lcd-fifo.ini" ] || return 75
                        lcd_ini=powervr-lcd-fifo.ini ;;
                esac
            fi
            rc=0
            if [ "$renderer" = software ]; then
                "$dir/pcsx-openatm" "$dir/pcsx_rearmed_libretro.so" "$rom" <&0 || rc=$?
            elif [ -n "$lcd_ini" ]; then
                "$driver" --fbdev sh -c '
                    export LD_LIBRARY_PATH="$1${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
                    export XGB35_PVR_INI="$1/$2" OG_SGX_ASYNC_LCD=1
                    shift 2
                    exec "$@"
                ' sh "$dir" "$lcd_ini" "$dir/pcsx-openatm" "$dir/pcsx_rearmed_libretro.so" "$rom" <&0 || rc=$?
            else
                "$driver" --fbdev "$dir/pcsx-openatm" "$dir/pcsx_rearmed_libretro.so" "$rom" <&0 || rc=$?
            fi
        fi
        if [ "$rc" = 42 ] && [ -r /tmp/pcsx-relaunch.rom ]; then
            next_rom=$(sed -n '1p' /tmp/pcsx-relaunch.rom)
            rm -f /tmp/pcsx-relaunch.rom
            if [ -n "$next_rom" ] && [ -f "$next_rom" ]; then
                rom="$next_rom"
                continue
            fi
            break
        fi
        return "$rc"
    done
    return 0
}

if [ "$OPENATM_PORT_SESSION" = native ]; then
    trap cleanup_native EXIT
    run_interactive_loop
    exit $?
fi

xorg=$(pidof Xorg) || exit 75
restore_desktop() {
    restore_pcm_prealloc
    restore_project_x_gpu
    restore_sd
    kill -CONT $xorg 2>/dev/null || return 0
    if command -v xrefresh >/dev/null 2>&1; then
        DISPLAY="${DISPLAY:-:0}" timeout 3 xrefresh >/dev/null 2>&1 || :
    fi
}
trap restore_desktop EXIT
kill -STOP $xorg
run_interactive_loop
