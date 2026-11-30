# shellcheck shell=bash
# Sourced by the vkcube based test scripts (test_runtime_transitions.sh, test_perf.sh).
#
# Runs vkcube on a private headless display server instead of the desktop: no window appears, focus is never
# stolen, and the compositor cannot resize or clamp the window. Rendering always happens on the real GPU.
#
#   headless_display_start <x11|wayland> [WIDTHxHEIGHT]   start the server (default 1920x1080), export its
#                                                         display variables and VKCUBE_WSI_ARGS
#   headless_display_stop                                 stop it again (call from the script's cleanup trap)
#   headless_wsi_list                                     WSIs to test for VKBASALT_TEST_WSI (x11, wayland,
#                                                         both, or auto = both when kwin_wayland is installed)
#
# The two WSIs test different things: X11 covers the XCB/Xlib surface paths and the X11 input backend; Wayland
# covers the Wayland surface and input paths and is the only one with HDR, because HDR10 and scRGB swapchain
# color spaces come from the compositor's color management protocol.
#
# x11      Private Xvfb. Mesa hardware drivers (RADV, ANV) present on X11 through DRI3, which Xvfb lacks, so
#          MESA_VK_WSI_DEBUG=sw makes the WSI copy finished frames on the CPU; only presentation changes, and it
#          is a no-op for software drivers like lavapipe (CI). The slower presentation lets automatic GPU clocks
#          drop, so per frame GPU times read high: pin clocks for timing runs on x11.
# wayland  Private headless KWin (kwin_wayland --virtual). Exposes HDR10, HLG, scRGB, BT2020 and P3 color
#          spaces to Vulkan and presents natively, so GPU timings match the desktop.
#
# VKBASALT_TEST_VISIBLE=1 keeps the current desktop session instead (watch vkcube; x11 forces XWayland).
# A missing server binary falls back to the desktop with a notice when one is available.

HEADLESS_SERVER_PID=""
HEADLESS_SERVER_LOG=""
HEADLESS_SERVER_HOME=""
HEADLESS_WSI=""
VKCUBE_WSI_ARGS=""

headless_wsi_list() {
    case "${VKBASALT_TEST_WSI:-auto}" in
        x11) echo x11 ;;
        wayland) echo wayland ;;
        both) echo "x11 wayland" ;;
        auto)
            if command -v kwin_wayland >/dev/null 2>&1; then echo "x11 wayland"; else echo x11; fi
            ;;
        *) echo "VKBASALT_TEST_WSI must be x11, wayland, both or auto" >&2; return 1 ;;
    esac
}

headless_display_start() {
    local wsi="${1:-x11}" size="${2:-1920x1080}"
    HEADLESS_WSI="$wsi"
    case "$wsi" in
        x11) VKCUBE_WSI_ARGS="" ;;
        wayland) VKCUBE_WSI_ARGS="--wsi wayland" ;;
        *) echo "headless_display_start: unknown WSI '$wsi'" >&2; return 1 ;;
    esac

    if [ "${VKBASALT_TEST_VISIBLE:-0}" = 1 ]; then
        _headless_use_desktop "$wsi" "VKBASALT_TEST_VISIBLE=1"
        return
    fi
    if [ "$wsi" = wayland ]; then _headless_start_kwin "$size"; else _headless_start_xvfb "$size"; fi
}

# True while the private server runs (or when none was started). Lets a script tell a vkcube crash from the
# display server going away underneath it.
headless_display_alive() {
    [ -z "${HEADLESS_SERVER_PID:-}" ] || kill -0 "$HEADLESS_SERVER_PID" 2>/dev/null
}

# Prints why the server is gone; call when vkcube died unexpectedly.
headless_display_report() {
    if headless_display_alive; then
        echo "  Display server ($HEADLESS_WSI) is still running."
    else
        echo "  Display server ($HEADLESS_WSI) exited; last lines of $HEADLESS_SERVER_LOG:"
        tail -20 "$HEADLESS_SERVER_LOG" 2>/dev/null | sed 's/^/    /'
    fi
}

headless_display_stop() {
    if [ -n "${HEADLESS_SERVER_PID:-}" ]; then
        # The Wayland server runs in its own process group (setsid): end the bus and KWin's helpers too.
        if [ "$HEADLESS_WSI" = wayland ]; then
            kill -TERM -- "-$HEADLESS_SERVER_PID" 2>/dev/null || kill -TERM "$HEADLESS_SERVER_PID" 2>/dev/null || true
        else
            kill -TERM "$HEADLESS_SERVER_PID" 2>/dev/null || true
        fi
        wait "$HEADLESS_SERVER_PID" 2>/dev/null || true
        HEADLESS_SERVER_PID=""
    fi
    if [ -n "${HEADLESS_SERVER_HOME:-}" ]; then
        rm -rf "$HEADLESS_SERVER_HOME"
        HEADLESS_SERVER_HOME=""
    fi
}

_headless_use_desktop() { # $1 = wsi, $2 = reason
    if [ "$1" = wayland ]; then
        [ -n "${WAYLAND_DISPLAY:-}" ] || { echo "No Wayland session for vkcube ($2)" >&2; return 1; }
        echo "Desktop ($2): vkcube runs on Wayland $WAYLAND_DISPLAY"
    else
        [ -n "${DISPLAY:-}" ] || { echo "No X11 display for vkcube ($2)" >&2; return 1; }
        unset WAYLAND_DISPLAY
        echo "Desktop ($2): vkcube runs on X11 $DISPLAY"
    fi
}

# Waits until $1 exists while $HEADLESS_SERVER_PID is alive (slow CI containers need a few seconds).
_headless_wait_for() {
    local _
    for _ in $(seq 150); do
        [ -e "$1" ] && return 0
        kill -0 "$HEADLESS_SERVER_PID" 2>/dev/null || return 1
        sleep 0.1
    done
    [ -e "$1" ]
}

_headless_start_xvfb() {
    local size="$1" n
    if ! command -v Xvfb >/dev/null 2>&1; then
        _headless_use_desktop x11 "Xvfb not installed, install xorg-server-xvfb for headless runs"
        return
    fi
    # First display number without a socket or lock, so a stale server or another run is never reused.
    for n in $(seq 90 130); do
        [ -e "/tmp/.X11-unix/X$n" ] || [ -e "/tmp/.X$n-lock" ] || break
    done
    local log="/tmp/vkbasalt_xvfb_$n.$$.log"
    HEADLESS_SERVER_LOG="$log"
    Xvfb ":$n" -screen 0 "${size}x24" -nolisten tcp > "$log" 2>&1 &
    HEADLESS_SERVER_PID=$!
    if ! _headless_wait_for "/tmp/.X11-unix/X$n"; then
        echo "Xvfb :$n failed to start:" >&2
        cat "$log" >&2
        HEADLESS_SERVER_PID=""
        return 1
    fi
    export DISPLAY=":$n"
    unset WAYLAND_DISPLAY
    export MESA_VK_WSI_DEBUG="${MESA_VK_WSI_DEBUG:+$MESA_VK_WSI_DEBUG,}sw"
    echo "Headless X11: vkcube runs on private Xvfb $DISPLAY (${size})"
}

_headless_start_kwin() {
    local size="$1"
    if ! command -v kwin_wayland >/dev/null 2>&1; then
        _headless_use_desktop wayland "kwin_wayland not installed"
        return
    fi
    local runtime="${XDG_RUNTIME_DIR:-/tmp/runtime-$(id -u)}" n
    mkdir -p "$runtime"
    chmod 700 "$runtime"
    export XDG_RUNTIME_DIR="$runtime"
    for n in $(seq 0 40); do
        [ -e "$runtime/vkbasalt-test-$n" ] || [ -e "$runtime/vkbasalt-test-$n.lock" ] || break
    done
    local socket="vkbasalt-test-$n" log="/tmp/vkbasalt_kwin_$n.$$.log"
    HEADLESS_SERVER_LOG="$log"

    # The test compositor must never touch the desktop session. On the session D-Bus it would register its own
    # kwin component with the desktop's kglobalaccel and deactivate it on exit, disabling the desktop's
    # shortcuts, and with the real HOME it would write its outputs into ~/.config. So it gets a clean
    # environment, a private bus and throwaway HOME/XDG dirs, and is not started without dbus-run-session.
    if ! command -v dbus-run-session >/dev/null 2>&1; then
        echo "dbus-run-session not found; refusing to start an unisolated test KWin (install dbus)" >&2
        return 1
    fi
    HEADLESS_SERVER_HOME="$(mktemp -d /tmp/vkbasalt-kwin-home.XXXXXX)"
    mkdir -p "$HEADLESS_SERVER_HOME"/{config,data,cache,state}
    # setsid puts the bus, KWin and its helpers in one process group so headless_display_stop ends all of them.
    env -i PATH="$PATH" LANG="${LANG:-C.UTF-8}" XDG_RUNTIME_DIR="$runtime" HOME="$HEADLESS_SERVER_HOME" \
        XDG_CONFIG_HOME="$HEADLESS_SERVER_HOME/config" XDG_DATA_HOME="$HEADLESS_SERVER_HOME/data" \
        XDG_CACHE_HOME="$HEADLESS_SERVER_HOME/cache" XDG_STATE_HOME="$HEADLESS_SERVER_HOME/state" \
        setsid dbus-run-session -- kwin_wayland --virtual --width "${size%x*}" --height "${size#*x}" \
        --socket "$socket" > "$log" 2>&1 &
    HEADLESS_SERVER_PID=$!
    if ! _headless_wait_for "$runtime/$socket"; then
        echo "kwin_wayland --virtual failed to start:" >&2
        cat "$log" >&2
        HEADLESS_SERVER_PID=""
        return 1
    fi
    export WAYLAND_DISPLAY="$socket"
    unset DISPLAY
    echo "Headless Wayland: vkcube runs on private KWin $WAYLAND_DISPLAY (${size}, HDR capable)"
}
