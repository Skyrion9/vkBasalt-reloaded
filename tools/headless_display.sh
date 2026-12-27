# shellcheck shell=bash
# Sourced by the vkcube based test scripts (test_runtime_transitions.sh, test_perf.sh).
#
# Runs vkcube on a private headless display server instead of the desktop: no window appears, focus is never
# stolen, and the compositor cannot resize or clamp the window. Rendering always happens on the real GPU.
#
#   headless_display_start <x11|wayland> [WIDTHxHEIGHT]   start the server (default 1920x1080), export its
#                                                         display variables and VKCUBE_WSI_ARGS
#   headless_display_stop                                 stop it again (call from the script's cleanup trap)
#   headless_display_share                                let child scripts reuse the running server (see below)
#   headless_wsi_list                                     WSIs to test for VKBASALT_TEST_WSI (x11, wayland,
#                                                         both, or auto = both when kwin_wayland is installed)
#
# The server and its watchdog are background jobs of the calling script, so never use a bare `wait` there: it
# would block until the script itself exits. Wait on the PID you need (`wait "$VK_PID"`).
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
# Every server gets a detached watchdog that stops it once the script that started it exits for any reason,
# including SIGKILL or a process group kill that skips the EXIT trap, so no display outlives its owner.
#
# Sharing: a driver script that runs several test scripts calls headless_display_start, then
# headless_display_share. Children whose headless_display_start asks for the same WSI and size use that server
# instead of starting their own, and their headless_display_stop leaves it running; the owner stops it.
#
# VKBASALT_TEST_VISIBLE=1 keeps the current desktop session instead (watch vkcube; x11 forces XWayland).
# A missing server binary falls back to the desktop with a notice when one is available.

HEADLESS_SERVER_PID=""
HEADLESS_SERVER_LOG=""
HEADLESS_SERVER_HOME=""
HEADLESS_WSI=""
HEADLESS_SIZE=""
HEADLESS_X_DISPLAY=""
HEADLESS_WATCHDOG_PID=""
HEADLESS_SHARED_PID=""
# shellcheck disable=SC2034 # used by the scripts that source this file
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
    HEADLESS_SIZE="$size"
    case "$wsi" in
        x11) VKCUBE_WSI_ARGS="" ;;
        wayland) VKCUBE_WSI_ARGS="--wsi wayland" ;;
        *) echo "headless_display_start: unknown WSI '$wsi'" >&2; return 1 ;;
    esac

    if [ "${VKBASALT_TEST_VISIBLE:-0}" = 1 ]; then
        _headless_use_desktop "$wsi" "VKBASALT_TEST_VISIBLE=1"
        return
    fi
    # The headless KWin's output is in SDR mode, where Auto HDR stays off. The layer pretends it has HDR (peak and SDR white in
    # nits), a script that wants an SDR display sets 0,0.
    [ "$wsi" = wayland ] && export VKBASALT_TEST_DISPLAY="${VKBASALT_TEST_DISPLAY:-250,78}"
    _headless_use_shared "$wsi" "$size" && return
    # A free display name is only taken once its server runs, so scripts that start at the same moment take turns.
    # The server must not inherit the lock, it would hold it until it ends.
    local status=0
    HEADLESS_LOCK_FD=""
    if command -v flock >/dev/null 2>&1; then
        exec {HEADLESS_LOCK_FD}> "/tmp/vkbasalt_display_start.$(id -u).lock"
        flock "$HEADLESS_LOCK_FD"
    else
        exec {HEADLESS_LOCK_FD}> /dev/null
    fi
    if [ "$wsi" = wayland ]; then _headless_start_kwin "$size"; else _headless_start_xvfb "$size"; fi || status=$?
    exec {HEADLESS_LOCK_FD}>&-
    [ "$status" -eq 0 ] || return "$status"
    _headless_start_watchdog
}

# Publishes the running server to child processes through VKBASALT_TEST_SHARED_DISPLAY
# (wsi|size|server pid|display name|runtime dir). Only the owner may call it, after headless_display_start.
headless_display_share() {
    [ -n "${HEADLESS_SERVER_PID:-}" ] || return 0
    local name="${DISPLAY:-}"
    [ "$HEADLESS_WSI" = wayland ] && name="$WAYLAND_DISPLAY"
    export VKBASALT_TEST_SHARED_DISPLAY="$HEADLESS_WSI|$HEADLESS_SIZE|$HEADLESS_SERVER_PID|$name|${XDG_RUNTIME_DIR:-}"
}

# Uses the server a parent shared when WSI and size match and it still runs. The server is not ours, so
# HEADLESS_SERVER_PID stays empty and headless_display_stop leaves it alone.
_headless_use_shared() { # $1 = wsi, $2 = size
    [ -n "${VKBASALT_TEST_SHARED_DISPLAY:-}" ] || return 1
    local wsi size pid name runtime
    IFS='|' read -r wsi size pid name runtime <<< "$VKBASALT_TEST_SHARED_DISPLAY"
    if [ "$wsi" != "$1" ] || [ "$size" != "$2" ] || ! kill -0 "$pid" 2>/dev/null; then
        echo "Shared display ($wsi $size) does not match $1 $2 or is gone; starting a private one"
        return 1
    fi
    HEADLESS_SHARED_PID="$pid"
    if [ "$wsi" = wayland ]; then
        export XDG_RUNTIME_DIR="$runtime" WAYLAND_DISPLAY="$name"
        unset DISPLAY
    else
        export DISPLAY="$name"
        unset WAYLAND_DISPLAY
        case ",${MESA_VK_WSI_DEBUG:-}," in *,sw,*) ;; *) export MESA_VK_WSI_DEBUG="${MESA_VK_WSI_DEBUG:+$MESA_VK_WSI_DEBUG,}sw" ;; esac
    fi
    echo "Headless $wsi: reusing shared display $name ($size)"
}

# Detached (own session, so a process group kill of the owner does not reach it) helper that waits for this
# shell to exit, then stops the server group and removes its throwaway HOME. headless_display_stop ends it
# first on a normal exit, so it only acts when the EXIT trap never ran.
_headless_start_watchdog() {
    [ -n "${HEADLESS_SERVER_PID:-}" ] || return 0
    # shellcheck disable=SC2016 # expanded by the inner bash from its arguments
    setsid bash -c '
        tail --pid="$1" -f /dev/null 2>/dev/null
        kill -TERM -- "-$2" 2>/dev/null || kill -TERM "$2" 2>/dev/null
        for _ in $(seq 50); do kill -0 "$2" 2>/dev/null || pgrep -g "$2" >/dev/null 2>&1 || break; sleep 0.1; done
        kill -KILL -- "-$2" 2>/dev/null || kill -KILL "$2" 2>/dev/null
        [ -n "$3" ] && rm -rf "$3"
        # A killed Xvfb cannot remove its lock and socket; drop them only while the lock still names it.
        if [ -n "$4" ] && [ "$(tr -d " " < "/tmp/.X$4-lock" 2>/dev/null)" = "$2" ]; then
            rm -f "/tmp/.X$4-lock" "/tmp/.X11-unix/X$4"
        fi
    ' headless-watchdog "$$" "$HEADLESS_SERVER_PID" "${HEADLESS_SERVER_HOME:-}" "${HEADLESS_X_DISPLAY:-}" \
        < /dev/null > /dev/null 2>&1 &
    HEADLESS_WATCHDOG_PID=$!
}

# True while the private server runs (or when none was started). Lets a script tell a vkcube crash from the
# display server going away underneath it.
headless_display_alive() {
    local pid="${HEADLESS_SERVER_PID:-${HEADLESS_SHARED_PID:-}}"
    [ -z "$pid" ] || kill -0 "$pid" 2>/dev/null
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
    # The watchdog would otherwise signal the server PID again after it may have been reused.
    if [ -n "${HEADLESS_WATCHDOG_PID:-}" ]; then
        kill -TERM -- "-$HEADLESS_WATCHDOG_PID" 2>/dev/null || kill -TERM "$HEADLESS_WATCHDOG_PID" 2>/dev/null || true
        wait "$HEADLESS_WATCHDOG_PID" 2>/dev/null || true
        HEADLESS_WATCHDOG_PID=""
    fi
    HEADLESS_SHARED_PID=""
    if [ -n "${HEADLESS_SERVER_PID:-}" ]; then
        # The Wayland server runs in its own process group (setsid): end the bus and KWin's helpers too.
        if [ "$HEADLESS_WSI" = wayland ]; then
            kill -TERM -- "-$HEADLESS_SERVER_PID" 2>/dev/null || kill -TERM "$HEADLESS_SERVER_PID" 2>/dev/null || true
        else
            kill -TERM "$HEADLESS_SERVER_PID" 2>/dev/null || true
        fi
        wait "$HEADLESS_SERVER_PID" 2>/dev/null || true
        # KWin writes its config while shutting down; only remove its throwaway HOME once the whole group
        # is gone, or the late writes recreate it.
        if [ "$HEADLESS_WSI" = wayland ]; then
            local _
            for _ in $(seq 50); do
                pgrep -g "$HEADLESS_SERVER_PID" >/dev/null 2>&1 || break
                sleep 0.1
            done
            pkill -KILL -g "$HEADLESS_SERVER_PID" 2>/dev/null || true
        fi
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
    Xvfb ":$n" -screen 0 "${size}x24" -nolisten tcp > "$log" 2>&1 {HEADLESS_LOCK_FD}>&- &
    HEADLESS_SERVER_PID=$!
    if ! _headless_wait_for "/tmp/.X11-unix/X$n"; then
        echo "Xvfb :$n failed to start:" >&2
        cat "$log" >&2
        HEADLESS_SERVER_PID=""
        return 1
    fi
    export DISPLAY=":$n"
    HEADLESS_X_DISPLAY="$n"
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
    # Private bus without service directories: nothing can be D-Bus activated inside the test session.
    # The standard session config would start desktop services such as xdg-desktop-portal on demand, which
    # fail without a desktop and block their callers until the activation timeout.
    cat > "$HEADLESS_SERVER_HOME/bus.conf" << 'BUSCONF'
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <keep_umask/>
  <listen>unix:tmpdir=/tmp</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
BUSCONF
    # Without --no-lockscreen every test KWin can start a kscreenlocker of its own.
    # setsid puts the bus, KWin and its helpers in one process group so headless_display_stop ends all of them.
    env -i PATH="$PATH" LANG="${LANG:-C.UTF-8}" XDG_RUNTIME_DIR="$runtime" HOME="$HEADLESS_SERVER_HOME" \
        XDG_CONFIG_HOME="$HEADLESS_SERVER_HOME/config" XDG_DATA_HOME="$HEADLESS_SERVER_HOME/data" \
        XDG_CACHE_HOME="$HEADLESS_SERVER_HOME/cache" XDG_STATE_HOME="$HEADLESS_SERVER_HOME/state" \
        setsid dbus-run-session --config-file="$HEADLESS_SERVER_HOME/bus.conf" -- kwin_wayland --virtual --no-lockscreen --width "${size%x*}" --height "${size#*x}" \
        --socket "$socket" > "$log" 2>&1 {HEADLESS_LOCK_FD}>&- &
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
