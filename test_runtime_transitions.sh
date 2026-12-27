#!/bin/bash
set -euo pipefail

# vkcube runs on a private headless display (tools/headless_display.sh). VKBASALT_TEST_WSI selects x11, wayland,
# both, or auto (default: both when kwin_wayland is installed, else x11). X11 and Wayland exercise different
# surface and input paths, and only Wayland offers HDR swapchains. Each WSI gets a full, independent pass, both
# at the same time. Some checks depend on timing, so a pass that fails there is repeated alone and that result counts;
# a single WSI (always the case in CI, which has no KWin) runs in this process.
#
# VKBASALT_TEST_OUT      directory for all logs, kept afterwards. With several WSIs each gets a subdirectory.
#                        Default: a private one in /tmp that is only kept when the run fails.
# VKBASALT_TEST_SETTLE   seconds each finished chain keeps presenting before the next stage (default 0.4, or 2 with
#                        a pinned software driver, which needs that long for a few frames).
# shellcheck source=tools/headless_display.sh
source "$(dirname "${BASH_SOURCE[0]}")/tools/headless_display.sh"
OUT_IS_TEMP=false
if [ -z "${VKBASALT_TEST_OUT:-}" ]; then
    OUT_IS_TEMP=true
    VKBASALT_TEST_OUT="$(mktemp -d /tmp/vkbasalt_test.XXXXXX)"
fi
mkdir -p "$VKBASALT_TEST_OUT"
OUT="$(cd "$VKBASALT_TEST_OUT" && pwd)"
if [ -z "${VKBASALT_TEST_WSI_RUN:-}" ]; then
    WSI_LIST="$(headless_wsi_list)"
    if [ "$WSI_LIST" = x11 ] || [ "$WSI_LIST" = wayland ]; then
        export VKBASALT_TEST_WSI_RUN="$WSI_LIST"
    else
        overall=0
        declare -A pids=()
        for wsi in $WSI_LIST; do
            mkdir -p "$OUT/$wsi"
            VKBASALT_TEST_WSI_RUN="$wsi" VKBASALT_TEST_OUT="$OUT/$wsi" "$0" "$@" > "$OUT/$wsi.txt" 2>&1 &
            pids[$wsi]=$!
        done
        trap 'kill -TERM "${pids[@]}" 2> /dev/null; wait' EXIT
        trap 'exit 130' INT TERM
        repeat=()
        for wsi in $WSI_LIST; do
            status=0
            wait "${pids[$wsi]}" || status=$?
            echo ""
            echo "################ WSI: $wsi ################"
            cat "$OUT/$wsi.txt"
            [ "$status" -eq 0 ] || repeat+=("$wsi")
        done
        trap - EXIT INT TERM
        for wsi in ${repeat[@]+"${repeat[@]}"}; do
            echo ""
            echo "################ WSI: $wsi, failed next to the other one, repeated alone ################"
            VKBASALT_TEST_WSI_RUN="$wsi" VKBASALT_TEST_OUT="$OUT/${wsi}_alone" "$0" "$@" || overall=1
        done
        echo ""
        if [ "$overall" = 0 ]; then
            echo "✅ All WSIs passed: $WSI_LIST"
            [ "$OUT_IS_TEMP" = false ] || rm -rf "$OUT"
        else
            echo "❌ At least one WSI failed: $WSI_LIST (logs: $OUT)"
        fi
        exit "$overall"
    fi
fi
WSI="$VKBASALT_TEST_WSI_RUN"

# --- Setup ---
# Every stage rewrites the global config, so run against a throwaway HOME. Otherwise the last stage's effects stay
# behind as the user's default for every game. The loader still has to find layers installed for the user.
export XDG_DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
TEST_HOME=$(mktemp -d /tmp/vkbasalt_test_home.XXXXXX)
export HOME="$TEST_HOME"
CONFIG_DIR="${HOME}/.config/vkBasalt-reloaded"
CONFIG_PATH="${CONFIG_DIR}/vkBasalt-reloaded.conf"
mkdir -p "$CONFIG_DIR"

# This ensures the global config is the first priority instead of per-game config for the test harness,
rm -f "${CONFIG_DIR}/games/vkcube_"*.conf

# X11, Wayland and Vulkan need an XDG_RUNTIME_DIR, which CI containers lack. A private one also keeps runs apart. It is not
# inside $OUT because socket paths are limited to about 100 characters.
TEST_RUNTIME=""
if [ "${VKBASALT_TEST_VISIBLE:-0}" != 1 ]; then
    TEST_RUNTIME=$(mktemp -d /tmp/vkbasalt_test_run.XXXXXX)
    export XDG_RUNTIME_DIR="$TEST_RUNTIME"
fi

export ENABLE_VKBASALT_RELOADED=1
export VKBASALT_FORCE_HDR_PGO=1
# Wayland offers real HDR swapchains, so autoHdr in each stage decides on its own; forcing would mutate every
# stage to HDR and hide the SDR <-> HDR transitions. X11 keeps the flag (CI behaviour), although X11 servers
# offer no HDR color spaces.
[ "$WSI" = wayland ] && unset VKBASALT_FORCE_HDR_PGO
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
export VK_LOADER_DEBUG=all
# Finds missing barriers and semaphores. Only the variable turns it on, the settings file does not. 0 disables it.
export VK_LAYER_VALIDATE_SYNC="${VK_LAYER_VALIDATE_SYNC:-1}"
# trace also logs when a swapchain goes straight to passthrough, the only sign of an empty chain. Nothing logs per frame.
export VKBASALT_LOG_LEVEL=trace
# Logs how often the layer submits on its own, see check_submits
export VKBASALT_TEST_COUNT_SUBMITS=1
# Logs where the overlay's buttons are, see click_widget
export VKBASALT_TEST_LOG_WIDGETS=1
# Private reload trigger. Every process running the layer (a game or launcher on the desktop) polls and consumes
# the default /tmp/vkbasalt_reload_trigger, which steals stage reloads at random and reloads those apps as well.
export VKBASALT_RELOAD_TRIGGER="/tmp/vkbasalt_reload_trigger.test.$$"
export VK_LAYER_SETTINGS_PATH="$OUT/vk_layer_settings.txt"

# Simplified validation settings: 'verbose' causes OOM/segfaults on llvmpipe in CI.
# message_id_filter must stay unquoted: the settings file parser keeps a quote as part of the
# adjacent ID, so a quoted list silently stops filtering its first entry.
cat > "$VK_LAYER_SETTINGS_PATH" << EOF
khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG
khronos_validation.report_flags = error,warn
khronos_validation.log_filename = $OUT/validation_errors.log
khronos_validation.message_id_filter = 0x1e7883ea,0x84029a9f,0x2e2f4d65
EOF
# Newer validation layers (1.4.341 does) leave memory accesses by shaders out of the synchronization checks unless asked:
# they guess them from the shader code. VKBASALT_TEST_STRICT_SYNC=1 asks. Read each report, a buffer that a shader declares but
# never writes is reported as written.
if [ "${VKBASALT_TEST_STRICT_SYNC:-0}" = 1 ]; then
    echo "khronos_validation.syncval_shader_accesses_heuristic = true" >> "$VK_LAYER_SETTINGS_PATH"
fi

VAL_LOG="$OUT/validation_errors.log"
STDERR_LOG="$OUT/vkcube_stderr.log"
STDOUT_LOG="$OUT/vkcube_stdout.log"
STAGE_LOG="$OUT/validation_stages.log"

rm -f "$VAL_LOG" "$STDERR_LOG" "$STDOUT_LOG" "$STAGE_LOG" "$OUT"/extra_*
touch "$VAL_LOG" "$STDERR_LOG" "$STAGE_LOG"

VK_PID=""


# Installed before vkcube launches. Any early exit under set -e must still reap the child,
cleanup() {
    rm -f "$VKBASALT_RELOAD_TRIGGER"
    if [ -n "${VK_PID:-}" ] && kill -0 "$VK_PID" 2>/dev/null; then
        kill -TERM "$VK_PID" 2>/dev/null || true
        for i in {1..20}; do
            if ! kill -0 "$VK_PID" 2>/dev/null; then break; fi
            sleep 0.1
        done
        if kill -0 "$VK_PID" 2>/dev/null; then kill -KILL "$VK_PID" 2>/dev/null || true; fi
        wait "$VK_PID" 2>/dev/null || true
    fi
    headless_display_stop
    rm -rf "$TEST_HOME" ${TEST_RUNTIME:+"$TEST_RUNTIME"}
}
trap cleanup EXIT INT TERM

VALIDATION_AVAILABLE=true
if ! ls /usr/share/vulkan/explicit_layer.d/*khronos*validation* >/dev/null 2>&1; then
    echo "WARNING: Khronos validation layer manifest not found."
    VALIDATION_AVAILABLE=false
fi

# Headless by default (no focus stealing); VKBASALT_TEST_VISIBLE=1 runs on the desktop. CI containers have no
# DISPLAY and get the same private Xvfb as local runs.
headless_display_start "$WSI" 1920x1080

# Upper bound only; the cleanup trap ends vkcube when the pass is done. Stages wait until they have settled, so
# slow hosts (CI containers, a busy desktop) need more than the nominal ~3 minutes.
# Don't use a short timeout, or vkcube will be killed early.
# vkcube runs with mailbox presentation: in FIFO mode its render loop blocks until the display server
# releases a buffer, and the layer only sees the reload trigger when vkcube presents, so stages would apply in
# bursts or time out. CI pins a software ICD through VK_ICD_FILENAMES and keeps vkcube's default present mode
# on X11, so its behaviour stays unchanged.
VKCUBE_PRESENT_ARGS=""
if [ "$WSI" = wayland ] || [ -z "${VK_ICD_FILENAMES:-}" ]; then
    VKCUBE_PRESENT_ARGS="--present_mode 1"
fi
# shellcheck disable=SC2086 # both are empty or plain option lists
timeout --signal=TERM --kill-after=5 600 vkcube $VKCUBE_WSI_ARGS $VKCUBE_PRESENT_ARGS > "$STDOUT_LOG" 2> "$STDERR_LOG" &
VK_PID=$!

# xdotool is no longer needed. The magic file trigger handles reloads without window focus.

get_val_log_lines() {
    if [ -f "$VAL_LOG" ]; then wc -l < "$VAL_LOG" | tr -d ' '; else echo 0; fi
}

get_stderr_log_lines() {
    if [ -f "$STDERR_LOG" ]; then wc -l < "$STDERR_LOG" | tr -d ' '; else echo 0; fi
}

# Prints what the layer runs, from its log lines after line $1: "none" until a chain was finished, "passthrough", or
# "chain:" followed by the created effects in order. "+hdr" at the end means the output is converted to HDR.
chain_state() {
    tail -n +"$(($1 + 1))" "$STDERR_LOG" 2>/dev/null | awk '
        BEGIN { state = "none" }
        /current effectString |Rebuilding effects for swapchain/ && fresh { list = ""; hdr = ""; fresh = 0 }
        /created [^ ]+ effect/ && !/ReshadeEffect/ { sub(/.*created /, ""); if (/converts to HDR/) hdr = " +hdr"; list = list " " $1 }
        /created ReshadeEffect for / { list = list " " $NF }
        /Appended HDR Output Effect|using NitCalibrationEffect/ { hdr = " +hdr" }
        /wrote CommandBuffers/ { state = "chain:" list hdr; list = ""; hdr = ""; fresh = 1 }
        /passthroughActive=1 returning real/ { state = "passthrough"; list = ""; hdr = "" }
        END { print state }
    '
}

die_with_log() {
    echo "ERROR: $1"
    headless_display_report
    echo "--- Last 20 lines of vkcube stderr ($STDERR_LOG) ---"
    tail -n 20 "$STDERR_LOG" 2>/dev/null || true
    exit 1
}

if [ -n "${VK_ICD_FILENAMES:-}" ]; then SETTLE_DEFAULT=2; else SETTLE_DEFAULT=0.4; fi
SETTLE="${VKBASALT_TEST_SETTLE:-$SETTLE_DEFAULT}"

# Capture initial startup logs
for _ in $(seq 300); do
    kill -0 "$VK_PID" 2>/dev/null || die_with_log "vkcube failed to start or crashed immediately."
    [ "$(chain_state 0)" = none ] || break
    sleep 0.1
done
[ "$(chain_state 0)" != none ] || die_with_log "the layer never set up a swapchain. Is it installed or VK_IMPLICIT_LAYER_PATH set?"
# The installed system layer and a local build look the same in every other output, so say which one runs.
echo "Layer under test: $(grep -hoE '/[^"()]*libVkLayer_Basalt_reloaded\.so' "$STDERR_LOG" "$STDOUT_LOG" | sort -u | tr '\n' ' ')"
sleep "$SETTLE"
startup_val_lines=$(get_val_log_lines)
startup_stderr_lines=$(get_stderr_log_lines)

echo "=== Stage: Initial Startup ===" >> "$STAGE_LOG"
if [ "$startup_val_lines" -gt 0 ]; then
    head -n "$startup_val_lines" "$VAL_LOG" | sed 's/^/  /' >> "$STAGE_LOG"
else
    echo "  (No validation messages)" >> "$STAGE_LOG"
fi
echo "  Relevant vkBasalt Startup Logs:" >> "$STAGE_LOG"
{ head -n "$startup_stderr_lines" "$STDERR_LOG" | grep -E "vkBasalt (info|debug|warn|err):" | grep -vE "cursorScale|uiScale|fontScale|initImGui|ImGui DrawData|processFrame|INSERT KEY|Pure X11" | sed 's/^/    /' >> "$STAGE_LOG"; } || true
echo "" >> "$STAGE_LOG"

STAGE_FAILURES=0

# Returns once the reload trigger is consumed and the layer runs the chain $2, or after 30 s.
wait_for_chain() {
    local from_line="$1" expected="$2" _
    for _ in $(seq 300); do
        if [ ! -e "$VKBASALT_RELOAD_TRIGGER" ] && chain_matches "$(chain_state "$from_line")" "$expected"; then
            return 0
        fi
        kill -0 "$VK_PID" 2>/dev/null || return 0
        sleep 0.1
    done
}

# Without effects and HDR the layer either copies the image or, once its swapchain was rebuilt, does nothing.
chain_matches() { # $1 = state, $2 = expected state
    [ "$1" = "$2" ] || { [ "$2" = "chain:" ] && [ "$1" = passthrough ]; }
}

# Fails the current stage when the validation log has new errors or warnings after line $1.
check_validation() {
    local new_val
    new_val=$(tail -n +"$(($1 + 1))" "$VAL_LOG" | grep -E "Validation Error|Validation Warning" || true)
    if [ -n "$new_val" ]; then
        echo "  [FAIL] Validation Errors/Warnings detected:" >> "$STAGE_LOG"
        # shellcheck disable=SC2001 # indents every line
        sed 's/^/    /' <<< "$new_val" >> "$STAGE_LOG"
        STAGE_FAILURES=$((STAGE_FAILURES + 1))
    else
        echo "  [OK] No validation errors." >> "$STAGE_LOG"
    fi
}

check() { # $1 = description, rest = command that has to succeed
    local what="$1"
    shift
    if "$@"; then
        echo "  [OK] $what" >> "$STAGE_LOG"
    else
        echo "  [FAIL] $what" >> "$STAGE_LOG"
        echo "  ❌ $what"
        STAGE_FAILURES=$((STAGE_FAILURES + 1))
    fi
}

# True once a layer log line after line $1 matches $2, false after 30 s.
# WAIT_SECONDS=N waits longer than 30 s
wait_for_log() {
    local _
    for _ in $(seq $((${WAIT_SECONDS:-30} * 10))); do
        if tail -n +"$(($1 + 1))" "$STDERR_LOG" | grep -E "$2" > /dev/null; then return 0; fi
        kill -0 "$VK_PID" 2>/dev/null || return 1
        sleep 0.1
    done
    return 1
}

# Holds the keys $3... until the layer logs $2, so it also works when a slow driver only shows a few frames per second.
press_keys() {
    local name="$1" expected="$2" start_val start_stderr key
    shift 2
    start_val=$(get_val_log_lines)
    start_stderr=$(get_stderr_log_lines)
    echo "=== Keys: $name ===" >> "$STAGE_LOG"
    for key in "$@"; do xdotool keydown "$key"; done
    check "$name: layer logs '$expected'" wait_for_log "$start_stderr" "$expected"
    for key in "$@"; do xdotool keyup "$key"; done
    sleep "$SETTLE"
    check "$name: vkcube still runs" kill -0 "$VK_PID"
    check_validation "$start_val"
    echo "" >> "$STAGE_LOG"
}

# Moves the pointer to $1 $2 in vkcube's window. The layer logs the pointer on the screen and in the window.
move_pointer() {
    local offset root_x root_y local_x local_y
    offset="$(grep -oE 'root=[0-9-]+,[0-9-]+ local=[0-9-]+,[0-9-]+' "$STDERR_LOG" | tail -1 | tr -c '0-9\n-' ' ')"
    read -r root_x root_y local_x local_y <<< "$offset"
    xdotool mousemove $(($1 + root_x - local_x)) $(($2 + root_y - local_y))
    sleep "$SETTLE"
}

# Where the layer drew the overlay widget $1 last and whether it is scrolled into view: "x y visible" or "x y hidden"
widget_position() {
    grep -oE "Test widget: $1 at [0-9-]+ [0-9-]+ (visible|hidden)" "$STDERR_LOG" | tail -1 | sed 's/.* at //'
}

# Scrolls the overlay to the widget $1, which has to be on the open tab, and clicks it. Then the layer has to log $2.
click_widget() {
    local name="$1" expected="$2" from start_val x y state step
    start_val=$(get_val_log_lines)
    echo "=== Click: $name ===" >> "$STAGE_LOG"
    check "$name: is drawn" wait_for_log 0 "Test widget: $name at"
    for step in $(seq 60); do
        read -r x y state <<< "$(widget_position "$name")"
        [ "$state" = hidden ] || break
        [ "$step" -gt 1 ] || move_pointer "$x" 200 # the wheel scrolls what is under the pointer
        xdotool click 5
        sleep 0.1
    done
    check "$name: is in view" [ "$state" = visible ]
    sleep "$SETTLE" # the last steps of the wheel may still move it
    read -r x y state <<< "$(widget_position "$name")"
    from=$(get_stderr_log_lines)
    move_pointer "$x" "$y"
    xdotool mousedown 1
    sleep "$SETTLE"
    xdotool mouseup 1
    check "$name: layer logs '$expected'" wait_for_log "$from" "$expected"
    sleep "$SETTLE"
    check "$name: vkcube still runs" kill -0 "$VK_PID"
    check_validation "$start_val"
    echo "" >> "$STAGE_LOG"
}

# Every submit costs CPU time in each frame. Waits for 30 frames in which the layer submitted exactly $2 times.
check_submits() {
    local from
    from=$(get_stderr_log_lines)
    check "$1: $2 submits in 30 frames" wait_for_log "$from" "Test: $2 submits in 30 frames"
}

# True when directory $1 holds $2 screenshots, none of them (nearly) empty.
has_screenshots() {
    [ "$(find "$1" -type f -size +1k | wc -l)" -eq "$2" ]
}

# Replaces the running vkcube with a new one, for tests that need another environment. $1 names its logs, the rest are
# environment variables. It runs at the display's refresh rate and at a size where the FP16 test may start.
start_extra_vkcube() {
    local name="$1"
    shift
    kill -TERM "$VK_PID" 2>/dev/null || true
    wait "$VK_PID" 2>/dev/null || true
    rm -f "$PER_GAME_CONF" "$VKBASALT_RELOAD_TRIGGER"
    # A new process truncates the validation log, so each one gets its own files.
    STDERR_LOG="$OUT/extra_${name}_stderr.log"
    VAL_LOG="$OUT/extra_${name}_validation.log"
    : > "$VAL_LOG"
    sed "s|log_filename = .*|log_filename = $VAL_LOG|" "$VK_LAYER_SETTINGS_PATH" > "$OUT/extra_${name}_settings.txt"
    # shellcheck disable=SC2086 # plain option list
    env VK_LAYER_SETTINGS_PATH="$OUT/extra_${name}_settings.txt" "$@" timeout --signal=TERM --kill-after=5 120 \
        vkcube $VKCUBE_WSI_ARGS --width 1280 --height 720 > "$OUT/extra_${name}_stdout.log" 2> "$STDERR_LOG" &
    VK_PID=$!
}

# The shader variant CAS was last created with
cas_variant() {
    grep -oE 'shader variant: fp[0-9]+ for cas$' "$STDERR_LOG" | tail -1 | grep -oE 'fp[0-9]+'
}

# Compares the verdicts in the FP16 result file, oldest first, with $1.
fp16_results_are() {
    [ "$(awk '!/^#/ { print ($6 < $5) ? "faster" : "slower" }' "$FP16_RESULTS" | xargs)" = "$1" ]
}

run_stage() {
    local stage_name="$1"
    local config_content="$2"
    local expected_effects="$3" # effects in chain order, separated by spaces

    # The exact chain has to run: a stage that only checks for some success message also passes when an effect is missing.
    # Only Wayland offers HDR swapchains, there Auto HDR has to convert the output, and only when it is on.
    local expected_chain="chain:${expected_effects:+ $expected_effects}"
    if [ "$WSI" = wayland ] && [[ "$config_content" == *autoHdr=true* ]]; then expected_chain+=" +hdr"; fi

    # CRASH GUARD: If vkcube died during the previous reload, abort immediately.
    if ! kill -0 "$VK_PID" 2>/dev/null; then
        echo "  [FATAL] vkcube is no longer running! Aborting test suite." >> "$STAGE_LOG"
        echo "❌ FATAL: vkcube crashed or exited prematurely during reloads."
        headless_display_report
        echo "--- Last 20 lines of vkcube stderr ---"
        tail -n 20 "$STDERR_LOG"
        exit 1
    fi
    
    local start_val_lines
    start_val_lines=$(get_val_log_lines)
    local start_stderr_lines
    start_stderr_lines=$(get_stderr_log_lines)
    
    echo -e "$config_content" > "$CONFIG_PATH"
    touch "$CONFIG_PATH"
    
    # Trigger reload via the magic file mechanism.
    # The layer checks for $VKBASALT_RELOAD_TRIGGER every frame in vkBasalt_QueuePresentKHR.
    # This is 100% reliable, works on Wayland/X11/Proton, and doesn't interfere with signal handlers.
    touch "$VKBASALT_RELOAD_TRIGGER"
    wait_for_chain "$start_stderr_lines" "$expected_chain"
    # Present some frames with the new chain, so messages about them still land in this stage.
    sleep "$SETTLE"

    local end_stderr_lines
    end_stderr_lines=$(get_stderr_log_lines)
    
    echo "=== Stage: $stage_name ===" >> "$STAGE_LOG"
    echo "Config Applied:" >> "$STAGE_LOG"
    echo "$config_content" | sed 's/^/  /' >> "$STAGE_LOG"
    
    # 1. Validation errors
    check_validation "$start_val_lines"

    # 2. vkBasalt state verification
    if [ "$end_stderr_lines" -gt "$start_stderr_lines" ]; then
        local new_stderr
        new_stderr=$(sed -n "$((start_stderr_lines + 1)),$((end_stderr_lines))p" "$STDERR_LOG")
        
        local state
        state="$(chain_state "$start_stderr_lines")"
        if chain_matches "$state" "$expected_chain"; then
            echo "  [OK] Running '$state'." >> "$STAGE_LOG"
        else
            echo "  [FAIL] Expected '$expected_chain', got '$state'." >> "$STAGE_LOG"
            echo "  ❌ $stage_name: expected '$expected_chain', got '$state'"
            STAGE_FAILURES=$((STAGE_FAILURES + 1))
        fi
        
        echo "  Relevant vkBasalt Logs:" >> "$STAGE_LOG"
        { echo "$new_stderr" | grep -E "vkBasalt (info|debug|warn|err):" | grep -vE "cursorScale|uiScale|fontScale|initImGui|ImGui DrawData|processFrame|INSERT KEY|Pure X11|before applying effect" | sed 's/^/    /' >> "$STAGE_LOG"; } || true
    else
        echo "  [FAIL] The layer logged nothing, the reload never happened." >> "$STAGE_LOG"
        echo "  ❌ $stage_name: no reload"
        STAGE_FAILURES=$((STAGE_FAILURES + 1))
    fi
    echo "" >> "$STAGE_LOG"
}

# --- Test Scenarios ---
echo "=== Scenario 1: Effect Chain Growth ==="
run_stage "CMAA2 Only" "effects=cmaa2\nautoHdr=false\nenableOnLaunch=true" "cmaa2"
run_stage "CMAA2 + CrystalClear" "effects=cmaa2:crystalclear\nautoHdr=false\nenableOnLaunch=true" "cmaa2 crystalclear"
run_stage "CMAA2 + CrystalClear + CAS" "effects=cmaa2:crystalclear:cas\nautoHdr=false\nenableOnLaunch=true" "cmaa2 crystalclear cas"

echo "=== Scenario 2: AutoHDR Mutation Toggle ==="
# Note: On X11, AutoHDR mutation is skipped by design, so nitcalibration won't be appended.
run_stage "CAS + AutoHDR On" "effects=cas\nautoHdr=true\nenableOnLaunch=true" "cas"
run_stage "CAS + AutoHDR Off" "effects=cas\nautoHdr=false\nenableOnLaunch=true" "cas"

echo "=== Scenario 3: Scopes Lifecycle ==="
run_stage "CAS + Scopes On" "effects=cas\nscopesEnabled=true\nautoHdr=false\nenableOnLaunch=true" "cas"
run_stage "CAS + Scopes Off" "effects=cas\nscopesEnabled=false\nautoHdr=false\nenableOnLaunch=true" "cas"

echo "=== Scenario 4: Empty Chain -> Mega Chain ==="
run_stage "Empty Chain" "effects=\nautoHdr=false\nenableOnLaunch=true" ""
run_stage "Mega Chain + HDR + Scopes" "effects=fxaa:smaa:cmaa2:deband:dls:cas:clarity:clarityrcas:crystalclear\nautoHdr=true\nscopesEnabled=true\nenableOnLaunch=true" "fxaa smaa cmaa2 deband dls cas clarity clarityrcas crystalclear"

echo "=== Scenario 5: Rapid Toggle Spam ==="
for i in {1..5}; do
    run_stage "Spam CMAA2 On ($i)" "effects=cmaa2\nautoHdr=false\nenableOnLaunch=true" "cmaa2"
    run_stage "Spam Empty ($i)" "effects=\nautoHdr=false\nenableOnLaunch=true" ""
done
# CMAA2's image pool can't be kept, so this is passthrough at once. With a pool that fits, the layer waits 15 s first.
check_submits "Passthrough" 0

echo "=== Scenario 6: Individual Factory Effects Boot Test ==="
for effect in fxaa cas deband smaa lut dls clarity clarityrcas crystalclear cmaa2; do
    run_stage "Boot $effect" "effects=$effect\nautoHdr=false\nenableOnLaunch=true" "$effect"
done

# A LUT right after an effect is done by that effect's shader. That needs one image per frame instead of two, so switching it
# resizes the image pool.
run_stage "Merged LUT" "effects=cas:lut\nautoHdr=false\nenableOnLaunch=true" "cas"
check "Merged LUT: CAS applies it" grep -q "created cas effect (applies the LUT)" "$STDERR_LOG"
run_stage "Separate LUT" "effects=cas:lut\nlutMerge=false\nautoHdr=false\nenableOnLaunch=true" "cas lut"
run_stage "Merged LUT mid chain" "effects=smaa:lut:crystalclear\nautoHdr=false\nenableOnLaunch=true" "smaa crystalclear"
run_stage "LUT first and last" "effects=lut:fxaa:lut\nautoHdr=false\nenableOnLaunch=true" "lut fxaa"

# Approximate merge: clarity inside the effect before it, unless that would cost an exact merge
run_stage "Clarity not merged by default" "effects=cas:clarity\nautoHdr=false\nenableOnLaunch=true" "cas clarity"
for effect in fxaa smaa cas dls; do
    run_stage "Clarity in $effect" "effects=$effect:clarity\napproximateMerge=true\nautoHdr=false\nenableOnLaunch=true" "$effect"
    check "Clarity in $effect: merged" grep -q "created $effect effect (applies Clarity)" "$STDERR_LOG"
done
run_stage "Clarity and LUT in SMAA + HDR" "effects=smaa:clarity:lut\napproximateMerge=true\nautoHdr=true\nenableOnLaunch=true" "smaa"
check "Clarity and LUT in SMAA" grep -q "created smaa effect (applies Clarity) (applies the LUT)" "$STDERR_LOG"
run_stage "Clarity behind a merged LUT" "effects=cas:lut:clarity\napproximateMerge=true\nautoHdr=false\nenableOnLaunch=true" "cas clarity"
run_stage "Clarity in the second effect" "effects=smaa:cas:clarity\napproximateMerge=true\nautoHdr=false\nenableOnLaunch=true" "smaa cas"
run_stage "Clarity behind CMAA2" "effects=cmaa2:clarity\napproximateMerge=true\nautoHdr=false\nenableOnLaunch=true" "cmaa2 clarity"
run_stage "Merged LUT + HDR + Scopes" "effects=crystalclear:lut\nautoHdr=true\nscopesEnabled=true\nenableOnLaunch=true" "crystalclear"

echo "=== Scenario 7: HDR Calibration Modes ==="
run_stage "Manual Calibration" "effects=cas\nautoHdr=true\nhdrCalibrationMode=manual\nsdrWhitePointOverride=150\nhdrPeakOverride=800\nenableOnLaunch=true" "cas"
run_stage "Passthrough Mode" "effects=cas\nautoHdr=true\nhdrCalibrationMode=passthrough\nenableOnLaunch=true" "cas"
run_stage "Calibration Off" "effects=cas\nautoHdr=true\nhdrCalibrationMode=off\nenableOnLaunch=true" "cas"

echo "=== Scenario 8: Quality Preset Transitions ==="
run_stage "CMAA2 Low Preset" "effects=cmaa2\ncmaa2QualityPreset=Low\nautoHdr=false\nenableOnLaunch=true" "cmaa2"
run_stage "CMAA2 Ultra Preset" "effects=cmaa2\ncmaa2QualityPreset=Ultra\nautoHdr=false\nenableOnLaunch=true" "cmaa2"
run_stage "CrystalClear High Preset" "effects=crystalclear\ncrystalclearPresetApplied=High\nautoHdr=false\nenableOnLaunch=true" "crystalclear"

echo "=== Scenario 9: Per-Game Config Override ==="
# Dynamically extract the exact per-game config path the layer generated for this vkcube instance
PER_GAME_CONF=$(grep "config file (pergame):" "$STDERR_LOG" | head -1 | awk '{print $NF}' | tr -d '\r' || true)
if [ -n "$PER_GAME_CONF" ]; then
    mkdir -p "$(dirname "$PER_GAME_CONF")"
    cp "$PER_GAME_CONF" "${PER_GAME_CONF}.bak" 2>/dev/null || true
    
    # Test 1: Per-game overrides global (Global=fxaa, Per-Game=smaa -> expect smaa)
    echo -e "effects=smaa\nautoHdr=false\nenableOnLaunch=true" > "$PER_GAME_CONF"
    run_stage "Per-Game Override (SMAA)" "effects=fxaa\nautoHdr=false\nenableOnLaunch=true" "smaa"
    
    # Test 2: An empty per-game chain means no effects, not a fallback to the global chain
    echo -e "effects=\nautoHdr=false\nenableOnLaunch=true" > "$PER_GAME_CONF"
    run_stage "Per-Game Empty Chain" "effects=fxaa\nautoHdr=false\nenableOnLaunch=true" ""

    # Test 3: Remove per-game, fallback to global (Global=fxaa, Per-Game=deleted -> expect fxaa)
    rm -f "$PER_GAME_CONF"
    run_stage "Fallback to Global (FXAA)" "effects=fxaa\nautoHdr=false\nenableOnLaunch=true" "fxaa"
    
    # Restore original per-game config
    if [ -f "${PER_GAME_CONF}.bak" ]; then
        mv "${PER_GAME_CONF}.bak" "$PER_GAME_CONF"
    fi
else
    echo "  ❌ Could not determine the per-game config path from the startup logs."
    STAGE_FAILURES=$((STAGE_FAILURES + 1))
fi

echo "=== Scenario 10: Chain Order & Slice Routing ==="
# Tests the ping-pong vs in-place vs direct-write slice assignment logic
run_stage "CAS -> CMAA2 (Ping-Pong to In-Place)" "effects=cas:cmaa2\nautoHdr=false\nenableOnLaunch=true" "cas cmaa2"
run_stage "CMAA2 -> CAS (In-Place to Direct-Write)" "effects=cmaa2:cas\nautoHdr=false\nenableOnLaunch=true" "cmaa2 cas"

echo "=== Scenario 11: AutoHDR + Scopes Integration ==="
# Ensures FrameAnalyzer correctly reads from the compute source slice when AutoHDR is active
run_stage "AutoHDR + Scopes" "effects=cas\nautoHdr=true\nscopesEnabled=true\nenableOnLaunch=true" "cas"

echo "=== Scenario 12: Depth Capture Interception ==="
# Exercises the vkCreateImage interception path for depth buffers
run_stage "Depth Capture On" "effects=cas\ndepthCapture=on\nautoHdr=false\nenableOnLaunch=true" "cas"
run_stage "Depth Capture Off" "effects=cas\ndepthCapture=off\nautoHdr=false\nenableOnLaunch=true" "cas"

echo "=== Scenario 13: Live CMAA2 Toggle ==="
# CMAA2 needs storage images. Both ways have to recreate the image pool although the number of slices stays the same.
run_stage "CAS Before CMAA2" "effects=cas\nautoHdr=false\nenableOnLaunch=true" "cas"
from=$(get_stderr_log_lines)
run_stage "CMAA2 Added" "effects=cmaa2\nautoHdr=false\nenableOnLaunch=true" "cmaa2"
check "CMAA2 on: pool recreated with storage images" wait_for_log "$from" "needs storage images. Forcing swapchain rebuild"
from=$(get_stderr_log_lines)
run_stage "CMAA2 Removed" "effects=cas\nautoHdr=false\nenableOnLaunch=true" "cas"
check "CMAA2 off: pool recreated without storage images" wait_for_log "$from" "or storage usage. Forcing swapchain rebuild"

check_submits "One effect" 30

echo "=== Scenario 14: Hotkeys, Overlay, Screenshots ==="
SHOTS="$OUT/screenshots"
rm -rf "$SHOTS"
mkdir -p "$SHOTS"
# Keys may only ever go to our own Xvfb, never to the desktop. Wayland offers no way to press keys.
if [ -n "$HEADLESS_X_DISPLAY" ] && [ "$DISPLAY" = ":$HEADLESS_X_DISPLAY" ] && command -v xdotool xset > /dev/null; then
    xset r off # a repeating key would switch several tabs
    # A merged LUT has no pass, the overlay still has to find its settings, and saving them must keep the path
    printf 'LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n' > "$SHOTS/test.cube"
    run_stage "Interactive merged LUT" "effects=cas:lut\nlutFile=$SHOTS/test.cube\nautoHdr=false\nenableOnLaunch=true" "cas"
    press_keys "Overlay open for the LUT" "Overlay state is now: OPEN" Home
    click_widget "lut" "Test text: Parameters: lut"
    click_widget "Save & Apply" "wrote CommandBuffers"
    # The path is in the global config, so the game's own one must not get another. Saving once wrote the number 0 there.
    check "Merged LUT: saving keeps the file" awk '/^lutFile/ { bad = 1 } END { exit bad }' "$PER_GAME_CONF"
    # The list offers the LUT folder and the folder of the current file
    cp "$SHOTS/test.cube" "$CONFIG_DIR/luts/other.cube"
    click_widget "LUT list" "Test widget: other.cube at"
    click_widget "other.cube" "lutFile|wrote CommandBuffers"
    check "LUT list: the choice is saved" grep -q "^lutFile=.*/luts/other.cube" "$PER_GAME_CONF"
    check "Merged LUT: its sliders are saved" grep -q "^lutStrength=1" "$PER_GAME_CONF"
    rm -f "$PER_GAME_CONF"
    press_keys "Overlay closed after the LUT" "Overlay state is now: CLOSED" Home
    rm -f "$PER_GAME_CONF"
    # Auto-Sort on a chain in the opposite order
    run_stage "Interactive Auto-Sort" "effects=lut:crystalclear:clarityrcas:dls:cas:clarity:deband:fxaa:smaa:cmaa2\nautoHdr=false\nenableOnLaunch=true" \
        "lut crystalclear clarityrcas dls cas clarity deband fxaa smaa cmaa2"
    press_keys "Overlay open for Auto-Sort" "Overlay state is now: OPEN" Home
    click_widget "Auto-Sort" "created crystalclear effect \(applies the LUT\)"
    check "Auto-Sort: the order is saved" \
        grep -Eq "^effects *= *\"?cmaa2:smaa:fxaa:deband:clarity:cas:dls:clarityrcas:crystalclear:lut\"?$" "$PER_GAME_CONF"
    press_keys "Overlay closed after Auto-Sort" "Overlay state is now: CLOSED" Home
    rm -f "$PER_GAME_CONF"
    # FXAA next to CrystalClear: from a config file with a message over the game, then the way back in the overlay
    run_stage "Interactive FXAA + CrystalClear" "effects=fxaa:crystalclear\nautoHdr=false\nenableOnLaunch=true" "crystalclear"
    check "FXAA replaced: message while the overlay is closed" wait_for_log 0 "Test text: FXAA message: shown"
    press_keys "Overlay open for the FXAA question" "Test widget: Use both anyway at" Home
    click_widget "Use both anyway" "created fxaa effect"
    check "FXAA kept: the chain is saved" grep -Eq "^effects *= *\"?fxaa:crystalclear\"?$" "$PER_GAME_CONF"
    check "FXAA kept: the choice is saved" grep -Eq "^fxaaWithCrystalClear *= *\"?true\"?$" "$PER_GAME_CONF"
    check "FXAA kept: CrystalClear's own AA is as before" bash -c '! grep -q "^crystalclearEnableAA" "$1"' _ "$PER_GAME_CONF"
    press_keys "Overlay closed after the FXAA question" "Overlay state is now: CLOSED" Home
    rm -f "$PER_GAME_CONF"
    # In the other order, with a LUT between them
    run_stage "Interactive FXAA + CrystalClear, built in" "effects=crystalclear:lut:fxaa\nautoHdr=false\nenableOnLaunch=true" "crystalclear"
    press_keys "Overlay open for the FXAA question" "Test widget: Use the built in FXAA at" Home
    click_widget "Use the built in FXAA" "DrawData"
    check "FXAA replaced: the chain is saved" grep -Eq "^effects *= *\"?crystalclear:lut\"?$" "$PER_GAME_CONF"
    check "FXAA replaced: CrystalClear's AA is saved" grep -Eq "^crystalclearEnableAA *= *\"?1\"?$" "$PER_GAME_CONF"
    press_keys "Overlay closed after the FXAA question" "Overlay state is now: CLOSED" Home
    rm -f "$PER_GAME_CONF"
    # The name of the preset only shows while nothing was changed after picking it
    for effect in "crystalclear crystalclearPreset devfav crystalclearVibrance=0.9" "smaa smaaPreset high smaaThreshold=0.2"; do
        read -r name key preset change <<< "$effect"
        run_stage "Preset of $name" "effects=$name\n$key=$preset\nautoHdr=false\nenableOnLaunch=true" "$name"
        press_keys "$name: overlay open" "Overlay state is now: OPEN" Home
        click_widget "$name" "Test text: Preset: $preset$" # the overlay remembers what was selected before
        press_keys "$name: overlay closed" "Overlay state is now: CLOSED" Home
        run_stage "Preset of $name, changed" \
            "effects=$name\n$key=$preset\n${key%%Preset}PresetApplied=$preset\n$change\nautoHdr=false\nenableOnLaunch=true" "$name"
        press_keys "$name: overlay open" "Overlay state is now: OPEN" Home
        click_widget "$name" "Test text: Preset: \(Custom, from $preset\)" # the overlay remembers what was selected before
        press_keys "$name: overlay closed again" "Overlay state is now: CLOSED" Home
        rm -f "$PER_GAME_CONF"
    done
    # Two effects, so that the empty chain below recreates the smaller pool and gets into passthrough without waiting
    run_stage "Interactive FXAA + CAS" "effects=fxaa:cas\nautoHdr=false\nscreenshotPath=$SHOTS\nenableOnLaunch=true" "fxaa cas"
    press_keys "Effects off" "effects disabled" Insert
    press_keys "Effects on" "effects enabled" Insert
    press_keys "Screenshot with effects" "Screenshot saved" Delete
    check "Screenshot with effects was written" has_screenshots "$SHOTS" 1
    check_submits "Overlay closed" 30
    press_keys "Overlay open" "Overlay state is now: OPEN" Home
    check_submits "Overlay open" 60
    press_keys "Auto HDR tab starts the scopes" "created compute passes" shift Right
    # The numbers come from the GPU. This chain has no HDR output, so the scale is in percent.
    click_widget "Game" "Test text: Scope levels: Average [0-9.]+ % of white"
    # The layer logs where the button is, so no position is fixed here
    from=$(get_stderr_log_lines)
    click_widget "Settings tab" "Test widget: Take Screenshot at"
    check "Leaving the Auto HDR tab removes the scopes" wait_for_log "$from" "removed compute passes \(FrameAnalyzer\)"
    # The folder browser starts at the current folder. Taking that one must not change anything.
    click_widget "Browse..." "Test widget: Use This Folder at"
    click_widget "Use This Folder" "Test widget: Browse... at"
    check "Folder browser: the folder is saved" grep -qx "screenshotPath=$SHOTS" "$PER_GAME_CONF"
    click_widget "Take Screenshot" "Screenshot saved"
    check "Screenshot button: picture was written" has_screenshots "$SHOTS" 2
    check_submits "Screenshot button, overlay came back" 60
    press_keys "Overlay closed" "Overlay state is now: CLOSED" Home
    check_submits "Overlay closed again" 30
    press_keys "Reload" "config reloaded successfully" End
    press_keys "Auto HDR key" "AutoHDR (toggled|hotkey ignored)" Pause
    rm -f "$PER_GAME_CONF" # the overlay and the Auto HDR key may have saved one
    run_stage "Interactive Empty" "effects=\nautoHdr=false\nscreenshotPath=$SHOTS\nenableOnLaunch=true" ""
    press_keys "Screenshot without effects" "Screenshot saved" Delete
    check "Screenshot without effects was written" has_screenshots "$SHOTS" 3
    press_keys "Overlay open without effects" "Overlay state is now: OPEN" Home
    press_keys "Overlay closed without effects" "Overlay state is now: CLOSED" Home
    check_submits "Passthrough after the overlay closed" 0
else
    echo "  [SKIP] needs xdotool, xset and the private Xvfb"
fi

echo "=== Scenario 15: Native HDR10 Game ==="
if [ "$WSI" = wayland ] && [ "${VKBASALT_TEST_VISIBLE:-0}" != 1 ]; then
    printf 'effects=cas\nautoHdr=false\nhdrCalibrationMode=manual\nscreenshotPath=%s\nenableOnLaunch=true\n' "$SHOTS" > "$CONFIG_PATH"
    ${CC:-cc} -shared -fPIC "$(dirname "${BASH_SOURCE[0]}")/tools/vkcube_hdr10_shim.c" -o "$TEST_HOME/shim.so" -ldl
    start_extra_vkcube native_hdr LD_PRELOAD="$TEST_HOME/shim.so" VKBASALT_SCREENSHOT_AT_FRAME=60 VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=120
    echo "=== Stage: Native HDR10 ===" >> "$STAGE_LOG"
    check "Native HDR10: screenshot saved" wait_for_log 0 "Screenshot saved"
    check "Native HDR10: screenshot was written" has_screenshots "$SHOTS" 1
    check "Native HDR10: overlay opened" wait_for_log 0 "Overlay state is now: OPEN"
    sleep "$SETTLE"
    check "Native HDR10: vkcube still runs" kill -0 "$VK_PID"
    check "Native HDR10: HDR10 swapchain" grep -q "colorSpace=1000104008" "$STDERR_LOG"
    check "Native HDR10: chain is CAS plus HDR output" [ "$(chain_state 0)" = "chain: cas +hdr" ]
    check "Native HDR10: CAS writes the HDR output itself" grep -q "created cas effect (converts to HDR)" "$STDERR_LOG"
    check_validation 0
else
    echo "  [SKIP] needs the private Wayland server"
fi

echo "=== Scenario 16: HDR Debug Pattern ==="
if [ "$WSI" = wayland ] && [ "${VKBASALT_TEST_VISIBLE:-0}" != 1 ]; then
    echo "=== Stage: HDR debug pattern ===" >> "$STAGE_LOG"
    printf 'effects=cas\nautoHdr=true\nenableOnLaunch=true\nfp16AutoTest=off\n' > "$CONFIG_PATH"
    # It needs the SDR image and storage usage, so a merged effect is split up and the swapchain recreated, and back again.
    start_extra_vkcube hdr_debug VKBASALT_TEST_HDR_DEBUG_EVERY=120
    check "Debug pattern: starts merged" wait_for_log 0 "created cas effect \(converts to HDR\)"
    check "Debug pattern: added to the chain" wait_for_log 0 "Injected HDR Metadata Debug Pattern Effect"
    from=$(get_stderr_log_lines)
    check "Debug pattern: merged again when turned off" wait_for_log "$from" "created cas effect \(converts to HDR\)"
    sleep "$SETTLE"
    check "Debug pattern: vkcube still runs" kill -0 "$VK_PID"
    check_validation 0
else
    echo "  [SKIP] needs the private Wayland server"
fi

echo "=== Scenario 17: Test Scenes and Eye Adaptation ==="
if [ "$WSI" = wayland ] && [ "${VKBASALT_TEST_VISIBLE:-0}" != 1 ]; then
    echo "=== Stage: Test scenes ===" >> "$STAGE_LOG"
    printf 'effects=cas\nautoHdr=true\nhdrEyeAdaptation=1\nenableOnLaunch=true\nfp16AutoTest=off\n' > "$CONFIG_PATH"
    # Starts dark and changes to bright after 10 s. The eye follows the scene without a rebuild in between.
    start_extra_vkcube test_scene VKBASALT_TEST_SCENE=4 VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=60 \
        VKBASALT_TEST_OVERLAY_TAB=1 VKBASALT_TEST_LOG_WIDGETS=1
    check "Test scene: replaces the game's image" wait_for_log 0 "created test scene"
    check "Test scene: the effect still writes the HDR output" wait_for_log 0 "created cas effect \(converts to HDR\)"
    check "Test scene: dark" wait_for_log 0 "Test text: HDR scene: Scene: [3-9]\.[0-9] stops darker"
    check "Eye adaptation: more light in the dark" wait_for_log 0 "Test text: Eye Adaptation: \+1\.[0-9] stops for the dark"
    check "Eye adaptation: less when it gets bright" wait_for_log 0 "Test text: Eye Adaptation: -[01]\.[0-9] stops against glare"
    # The notes changed from dark to bright, the sliders below them must have stayed where they were. Not counting the start,
    # where the scopes recreate the swapchain and with it the overlay.
    check "Auto HDR tab: the layout stands still" awk \
        '/wrote CommandBuffers/ { dark = 0; moved = 0 } /Eye Adaptation: \+1/ { dark++ }
         dark > 1 && /Test widget: Midtone Bias Range at/ { moved = 1 } END { exit moved || dark < 2 }' "$STDERR_LOG"
    check_validation 0

    # The same in a native HDR10 game, where it is on by default, with a smaller range. The game's peak grows with it.
    ${CC:-cc} -shared -fPIC "$(dirname "${BASH_SOURCE[0]}")/tools/vkcube_hdr10_shim.c" -o "$TEST_HOME/shim.so" -ldl
    printf 'effects=cas\nautoHdr=false\nhdrPeakOverride=800\nenableOnLaunch=true\nfp16AutoTest=off\n' > "$CONFIG_PATH"
    start_extra_vkcube native_eye LD_PRELOAD="$TEST_HOME/shim.so" VKBASALT_TEST_SCENE=4 VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=60 \
        VKBASALT_TEST_OVERLAY_TAB=1 VKBASALT_TEST_LOG_WIDGETS=1
    check "Native eye adaptation: HDR10 swapchain" wait_for_log 0 "colorSpace=1000104008"
    check "Native eye adaptation: more light in the dark" wait_for_log 0 "Test text: Eye Adaptation: \+1\.0 stops for the dark"
    check "Native eye adaptation: the image gets it" wait_for_log 0 "Test text: HDR image: Image: (1\.9|2\.0)[0-9] times as bright"
    check "Native eye adaptation: the roll off knows" wait_for_log 0 "Test text: Bright Highlights: fits up to 1[56][0-9][0-9] nits into 800"
    check "Native eye adaptation: less when it gets bright" wait_for_log 0 "Test text: Eye Adaptation: -0\.[3-9] stops against glare"
    check_validation 0

    # Closing the overlay takes the scopes out of the chain, without a rebuild that would reset the adaptation
    printf 'effects=cas\nautoHdr=true\nhdrEyeAdaptation=1\nenableOnLaunch=true\nfp16AutoTest=off\n' > "$CONFIG_PATH"
    start_extra_vkcube close_scopes VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=60 VKBASALT_TEST_OVERLAY_TAB=1 \
        VKBASALT_TEST_CLOSE_OVERLAY_AT_FRAME=300
    check "Scopes: start with the tab" wait_for_log 0 "created compute passes"
    check "Scopes: removed after closing" wait_for_log 0 "removed compute passes \(FrameAnalyzer\)"
    from=$(grep -n "removed compute passes" "$STDERR_LOG" | tail -1 | cut -d: -f1)
    sleep "$SETTLE"
    check "Scopes: vkcube still runs" kill -0 "$VK_PID"
    check "Scopes: removed once and without a rebuild" awk -v to="$from" \
        '/created compute passes/ { n = 0 } /Rebuilding effects|CreateSwapchainKHR/ { n++ } NR == to { bad = n }
         NR > to && /Rebuilding effects|CreateSwapchainKHR|compute passes/ { bad++ } END { exit bad > 0 }' "$STDERR_LOG"
    check_validation 0

    # Dragging a slider of the Auto HDR tab must not rebuild anything, that would interrupt it and reset the adaptation
    printf 'effects=cas\nautoHdr=true\nhdrEyeAdaptation=0\nenableOnLaunch=true\nfp16AutoTest=off\n' > "$CONFIG_PATH"
    start_extra_vkcube tune_hdr VKBASALT_TEST_SCENE=1 VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=60 \
        VKBASALT_TEST_OVERLAY_TAB=1 VKBASALT_TEST_LOG_WIDGETS=1 VKBASALT_TEST_TUNE_HDR=hdrEyeAdaptation=1
    check "HDR slider: starts off" wait_for_log 0 "Test text: Eye Adaptation: off"
    check "HDR slider: changed" wait_for_log 0 "Test: tuned hdrEyeAdaptation=1"
    from=$(grep -n "Test: tuned" "$STDERR_LOG" | tail -1 | cut -d: -f1)
    check "HDR slider: applies" wait_for_log "$from" "Test text: HDR white: .* x 5\.[0-9]+ lift"
    check "HDR slider: without a rebuild" awk -v from="$from" \
        'NR > from && /Rebuilding effects|CreateSwapchainKHR|wrote CommandBuffers/ { bad = 1 } END { exit bad }' "$STDERR_LOG"
    check_validation 0
else
    echo "  [SKIP] needs the private Wayland server"
fi

echo "=== Scenario 18: FP16 Test ==="
# Software drivers would need minutes for it, and vkcube has to run at a known speed to rebuild the swapchain in the middle.
if [ "$WSI" = wayland ] && [ "${VKBASALT_TEST_VISIBLE:-0}" != 1 ] && [ -z "${VK_ICD_FILENAMES:-}" ]; then
    # A noisy measurement is repeated up to twice, each round takes about 10 s here
    WAIT_SECONDS=90
    FP16_RESULTS="$CONFIG_DIR/fp16_test_results"
    echo "=== Stage: FP16 test ===" >> "$STAGE_LOG"
    check "FP16: no result yet" [ ! -e "$FP16_RESULTS" ]
    printf 'effects=cas\nautoHdr=true\nenableOnLaunch=true\n' > "$CONFIG_PATH"
    start_extra_vkcube fp16_first
    check "FP16: test starts by itself" wait_for_log 0 "FP16 benchmark: CrystalClear"
    # From one merged effect to two effects: needs a second image per frame, so the swapchain is recreated.
    from=$(get_stderr_log_lines)
    printf 'effects=fxaa:cas\nautoHdr=true\nenableOnLaunch=true\n' > "$CONFIG_PATH"
    touch "$VKBASALT_RELOAD_TRIGGER"
    check "FP16: test survives a swapchain rebuild" wait_for_log "$from" "FP16 test: saved the result"
    check "FP16: the rebuild happened during the test" \
        awk '/FP16 benchmark: CrystalClear/ { t = 1 } /CreateSwapchainKHR RESULT/ && t { s = 1 } /FP16 test: saved/ { exit !s }' "$STDERR_LOG"
    check_validation 0

    # Without effects the game gets its own images back (passthrough), a test on request still has to run.
    printf 'effects=\nautoHdr=false\nenableOnLaunch=true\n' > "$CONFIG_PATH"
    start_extra_vkcube fp16_passthrough VKBASALT_TEST_FP16_BENCH_AT_FRAME=30
    check "FP16: saved result is used" wait_for_log 0 "FP16 test: using the saved result"
    check "FP16: requested test runs in passthrough" wait_for_log 0 "FP16 test: saved the result"
    check "FP16: that was passthrough" [ "$(chain_state 0)" = passthrough ]
    check_validation 0

    # The same GPU with another driver version, as in the key of the pipeline cache, where FP16 was clearly faster. The first
    # run then claims the opposite, the others don't.
    sed -i 's/^\([0-9a-f]*_[0-9a-f]*\)_[0-9]* .*/\1_1 1 1280 720 1.0 0.8/' "$FP16_RESULTS"
    printf 'effects=cas\nautoHdr=false\nenableOnLaunch=true\n' > "$CONFIG_PATH"
    start_extra_vkcube fp16_noise VKBASALT_TEST_FP16_SCALE=3:0.3:0.3
    check "FP16: tests again with another driver, unexpected result is repeated" wait_for_log 0 "FP16 test: unexpected result"
    check "FP16: repeated test finishes" wait_for_log 0 "FP16 test: saved the result"
    check "FP16: a single bad run is outvoted" fp16_results_are "faster faster"
    check "FP16: effects keep FP16" [ "$(cas_variant)" = fp16 ]

    start_extra_vkcube fp16_slower VKBASALT_TEST_FP16_SCALE=3:3:3 VKBASALT_TEST_FP16_BENCH_AT_FRAME=30
    check "FP16: confirmed change is saved" wait_for_log 0 "FP16 test: saved the result"
    check "FP16: a real change is accepted" fp16_results_are "faster slower"
    check "FP16: it took three runs" [ "$(grep -c 'FP16 benchmark: CrystalClear' "$STDERR_LOG")" = 3 ]
    check "FP16: running effects switch to FP32" wait_for_log 0 "shader variant: fp32 for cas"
    sleep "$SETTLE"
    check_validation 0

    start_extra_vkcube fp16_saved_slower
    check "FP16: the next game starts with FP32" wait_for_log 0 "shader variant: fp32 for cas"
    printf 'effects=cas\nautoHdr=false\nenableOnLaunch=true\nshaderFp16=on\n' > "$CONFIG_PATH"
    touch "$VKBASALT_RELOAD_TRIGGER"
    check "FP16: an explicit choice wins over the test" wait_for_log 0 "shader variant: fp16 for cas"
    check_validation 0
else
    echo "  [SKIP] needs the private Wayland server and a GPU"
fi

# --- Verification ---
echo ""
echo "=== Final Verification ($WSI) ==="

# On Wayland the HDR stages must really switch the swapchain to HDR10 and build the AutoHDR pipeline,
# otherwise they pass without exercising anything (as they always do on X11, which has no HDR).
if [ "$WSI" = wayland ]; then
    if grep -q 'colorSpace=1000104008' "$OUT/vkcube_stderr.log" && grep -q 'AutoHdrAnalyzer initialized' "$OUT/vkcube_stderr.log"; then
        echo "  [OK] HDR10 swapchain and AutoHDR analyzer exercised."
    else
        echo "❌ FATAL: Wayland run never created an HDR10 swapchain with the AutoHDR analyzer."
        STAGE_FAILURES=$((STAGE_FAILURES + 1))
    fi
fi

# The game's real images never need storage usage, only the layer's own do. The log prints the usage in decimal after "0x".
check "Real swapchain has no storage usage" awk 'match($0, /usage=0x[0-9]+/) { u = substr($0, RSTART + 8, RLENGTH - 8); if (int(u / 8) % 2) bad = 1 } END { exit bad }' "$OUT/vkcube_stderr.log"

if [ "${VALIDATION_AVAILABLE}" = false ]; then
    echo "⚠️  Khronos validation layer not installed; skipping validation checks."
    [ "$STAGE_FAILURES" -eq 0 ] || echo "❌ TEST FAILED: $STAGE_FAILURES stage(s), see $STAGE_LOG"
    exit $((STAGE_FAILURES > 0))
fi

COMBINED_LOG=$(mktemp)
# VK_LOADER_DEBUG output is the only place the loader prints the layer name, and it goes to
# vkcube's stdout, not stderr. Without this the guard below fails on a perfectly clean run.
cat "$OUT"/validation_errors.log "$OUT"/vkcube_*.log > "$COMBINED_LOG"
find "$OUT" -maxdepth 1 -name 'extra_*.log' -exec cat {} + >> "$COMBINED_LOG"

if ! grep -qi "khronos_validation" "$COMBINED_LOG"; then
  echo "WARNING: No evidence the Khronos validation layer loaded."
  echo "Checked: the logs in $OUT"
  rm -f "$COMBINED_LOG"
  exit 1
fi

if grep -qE "Validation Error|Validation Warning|VK_ERROR_DEVICE_LOST|Device lost" "$COMBINED_LOG"; then
    echo "❌ FATAL: Global validation errors or warnings detected!"
    STAGE_FAILURES=$((STAGE_FAILURES + 1))
fi

rm -f "$COMBINED_LOG"

if [ "$STAGE_FAILURES" -gt 0 ]; then
    echo "❌ TEST FAILED: $STAGE_FAILURES stage(s) had validation errors or missing effects."
    echo "Please review the stage breakdown below to see exactly what the layer did:"
    echo "--------------------------------------------------------------------------------"
    cat "$STAGE_LOG"
    echo "--------------------------------------------------------------------------------"
    echo "Logs: $OUT"
    exit 1
fi

echo "✅ All runtime transitions survived cleanly. Zero validation errors and all effects verified in logs."
[ "$OUT_IS_TEMP" = false ] || rm -rf "$OUT"
