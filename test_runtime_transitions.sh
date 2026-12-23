#!/bin/bash
set -euo pipefail

# vkcube runs on a private headless display (tools/headless_display.sh). VKBASALT_TEST_WSI selects x11, wayland,
# both, or auto (default: both when kwin_wayland is installed, else x11). X11 and Wayland exercise different
# surface and input paths, and only Wayland offers HDR swapchains. Each WSI gets a full, independent pass;
# a single WSI (always the case in CI, which has no KWin) runs in this process exactly as before.
# shellcheck source=tools/headless_display.sh
source "$(dirname "${BASH_SOURCE[0]}")/tools/headless_display.sh"
if [ -z "${VKBASALT_TEST_WSI_RUN:-}" ]; then
    WSI_LIST="$(headless_wsi_list)"
    if [ "$WSI_LIST" = x11 ] || [ "$WSI_LIST" = wayland ]; then
        export VKBASALT_TEST_WSI_RUN="$WSI_LIST"
    else
        overall=0
        for wsi in $WSI_LIST; do
            echo ""
            echo "################ WSI: $wsi ################"
            VKBASALT_TEST_WSI_RUN="$wsi" "$0" "$@" || overall=1
            # Keep each pass's logs; the next pass reuses the /tmp paths.
            for f in /tmp/validation_stages.log /tmp/validation_errors.log /tmp/vkcube_stderr.log /tmp/vkcube_stdout.log; do
                [ -f "$f" ] && cp "$f" "${f%.log}_$wsi.log"
            done
        done
        echo ""
        [ "$overall" = 0 ] && echo "✅ All WSIs passed: $WSI_LIST" || echo "❌ At least one WSI failed: $WSI_LIST (logs: /tmp/*_<wsi>.log)"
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

# Fix CI environment issues: XDG_RUNTIME_DIR must exist for X11/Wayland/Vulkan to work properly
export XDG_RUNTIME_DIR=/tmp/runtime-root
mkdir -p "$XDG_RUNTIME_DIR"
chmod 700 "$XDG_RUNTIME_DIR"

export ENABLE_VKBASALT_RELOADED=1
export VKBASALT_FORCE_HDR_PGO=1
# Wayland offers real HDR swapchains, so autoHdr in each stage decides on its own; forcing would mutate every
# stage to HDR and hide the SDR <-> HDR transitions. X11 keeps the flag (CI behaviour), although X11 servers
# offer no HDR color spaces.
[ "$WSI" = wayland ] && unset VKBASALT_FORCE_HDR_PGO
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
export VK_LOADER_DEBUG=all
export VKBASALT_LOG_LEVEL=debug
# Private reload trigger. Every process running the layer (a game or launcher on the desktop) polls and consumes
# the default /tmp/vkbasalt_reload_trigger, which steals stage reloads at random and reloads those apps as well.
export VKBASALT_RELOAD_TRIGGER="/tmp/vkbasalt_reload_trigger.test.$$"
export VK_LAYER_SETTINGS_PATH=/tmp/vk_layer_settings.txt

# Simplified validation settings: 'verbose' causes OOM/segfaults on llvmpipe in CI.
# message_id_filter must stay unquoted: the settings file parser keeps a quote as part of the
# adjacent ID, so a quoted list silently stops filtering its first entry.
cat > /tmp/vk_layer_settings.txt << 'EOF'
khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG
khronos_validation.report_flags = error,warn
khronos_validation.log_filename = /tmp/validation_errors.log
khronos_validation.message_id_filter = 0x1e7883ea,0x84029a9f,0x2e2f4d65
EOF

VAL_LOG="/tmp/validation_errors.log"
STDERR_LOG="/tmp/vkcube_stderr.log"
STAGE_LOG="/tmp/validation_stages.log"

rm -f "$VAL_LOG" "$STDERR_LOG" "$STAGE_LOG"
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
    rm -rf "$TEST_HOME"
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
timeout --signal=TERM --kill-after=5 600 vkcube $VKCUBE_WSI_ARGS $VKCUBE_PRESENT_ARGS > /tmp/vkcube_stdout.log 2> "$STDERR_LOG" &
VK_PID=$!
sleep 3

if ! kill -0 "$VK_PID" 2>/dev/null; then
    echo "ERROR: vkcube failed to start or crashed immediately."
    cat "$STDERR_LOG" 2>/dev/null || true
    exit 1
fi

# xdotool is no longer needed. The magic file trigger handles reloads without window focus.

get_val_log_lines() {
    if [ -f "$VAL_LOG" ]; then wc -l < "$VAL_LOG" | tr -d ' '; else echo 0; fi
}

get_stderr_log_lines() {
    if [ -f "$STDERR_LOG" ]; then wc -l < "$STDERR_LOG" | tr -d ' '; else echo 0; fi
}

# Capture initial startup logs
sleep 2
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

# Returns once the reload trigger is consumed and every expected effect (or the empty chain fallback) appears in
# the stderr lines after $1, or after 15 s. Uses the same patterns as the stage verification.
wait_for_stage_settled() {
    local from_line="$1" expected="$2" _ eff settled
    for _ in $(seq 150); do
        if [ ! -e "$VKBASALT_RELOAD_TRIGGER" ]; then
            local new_log
            new_log="$(tail -n +"$((from_line + 1))" "$STDERR_LOG" 2>/dev/null || true)"
            settled=true
            if [ -n "$expected" ]; then
                for eff in $expected; do
                    grep -qiE "created $eff effect|current effectString $eff|falling back to plain transfer|Appended HDR Output Effect|using NitCalibrationEffect|created ReshadeEffect for $eff" <<< "$new_log" || settled=false
                done
            else
                grep -qiE "falling back to plain transfer|buildDefaultNoEffectChain|TransferEffect|effect string count: 0" <<< "$new_log" || settled=false
            fi
            [ "$settled" = true ] && return 0
        fi
        kill -0 "$VK_PID" 2>/dev/null || return 0
        sleep 0.1
    done
}

run_stage() {
    local stage_name="$1"
    local config_content="$2"
    local expected_effects="$3" # space-separated list of effect names to verify
    
    # CRASH GUARD: If vkcube died during the previous reload, abort immediately.
    if ! kill -0 "$VK_PID" 2>/dev/null; then
        echo "  [FATAL] vkcube is no longer running! Aborting test suite." >> "$STAGE_LOG"
        echo "❌ FATAL: vkcube crashed or exited prematurely during reloads."
        headless_display_report
        echo "--- Last 20 lines of vkcube stderr ---"
        tail -n 20 "$STDERR_LOG"
        exit 1
    fi
    
    local start_val_lines=$(get_val_log_lines)
    local start_stderr_lines=$(get_stderr_log_lines)
    
    echo -e "$config_content" > "$CONFIG_PATH"
    touch "$CONFIG_PATH"
    
    # Trigger reload via the magic file mechanism.
    # The layer checks for $VKBASALT_RELOAD_TRIGGER every frame in vkBasalt_QueuePresentKHR.
    # This is 100% reliable, works on Wayland/X11/Proton, and doesn't interfere with signal handlers.
    touch "$VKBASALT_RELOAD_TRIGGER"
    sleep 2 # Wait for swapchain rebuild / effect chain realloc to finish
    # Slow hosts (CI containers, a headless compositor rebuilding HDR swapchains under load) can need longer:
    # keep waiting up to 15 s more until the trigger was consumed and the log shows what the checks below expect.
    wait_for_stage_settled "$start_stderr_lines" "$expected_effects"
    
    local end_val_lines=$(get_val_log_lines)
    local end_stderr_lines=$(get_stderr_log_lines)
    
    echo "=== Stage: $stage_name ===" >> "$STAGE_LOG"
    echo "Config Applied:" >> "$STAGE_LOG"
    echo "$config_content" | sed 's/^/  /' >> "$STAGE_LOG"
    
    # 1. Validation errors
    if [ "$end_val_lines" -gt "$start_val_lines" ]; then
        local new_val
        new_val=$(sed -n "$((start_val_lines + 1)),$((end_val_lines))p" "$VAL_LOG")
        if grep -qE "Validation Error|Validation Warning" <<< "$new_val"; then
            echo "  [FAIL] Validation Errors/Warnings detected:" >> "$STAGE_LOG"
            echo "$new_val" | grep -E "Validation Error|Validation Warning" | sed 's/^/    /' >> "$STAGE_LOG"
            STAGE_FAILURES=$((STAGE_FAILURES + 1))
        else
            echo "  [OK] No validation errors." >> "$STAGE_LOG"
        fi
    else
        echo "  [OK] No validation messages." >> "$STAGE_LOG"
    fi
    
    # 2. vkBasalt state verification
    if [ "$end_stderr_lines" -gt "$start_stderr_lines" ]; then
        local new_stderr
        new_stderr=$(sed -n "$((start_stderr_lines + 1)),$((end_stderr_lines))p" "$STDERR_LOG")
        
        if grep -qE "Rebuilding effects|CreateSwapchainKHR|config file" <<< "$new_stderr"; then
            echo "  [OK] Config reload/swapchain rebuild detected in logs." >> "$STAGE_LOG"
        else
            echo "  [WARN] No explicit reload/rebuild log detected (layer might have cached it or hotkey missed)." >> "$STAGE_LOG"
        fi
        
        local effects_ok=true
        if [ -n "$expected_effects" ]; then
            for eff in $expected_effects; do
                if grep -qiE "created $eff effect|current effectString $eff|falling back to plain transfer|Appended HDR Output Effect|using NitCalibrationEffect|created ReshadeEffect for $eff" <<< "$new_stderr"; then
                    echo "  [OK] Effect '$eff' verified in logs." >> "$STAGE_LOG"
                else
                    echo "  [FAIL] Effect '$eff' NOT found in layer logs!" >> "$STAGE_LOG"
                    effects_ok=false
                fi
            done
        else
            if grep -qiE "falling back to plain transfer|buildDefaultNoEffectChain|TransferEffect|effect string count: 0" <<< "$new_stderr"; then
                echo "  [OK] Empty chain / transfer fallback verified." >> "$STAGE_LOG"
            else
                echo "  [WARN] Empty chain fallback not explicitly logged." >> "$STAGE_LOG"
            fi
        fi
        
        if [ "$effects_ok" = false ]; then
            STAGE_FAILURES=$((STAGE_FAILURES + 1))
        fi
        
        echo "  Relevant vkBasalt Logs:" >> "$STAGE_LOG"
        { echo "$new_stderr" | grep -E "vkBasalt (info|debug|warn|err):" | grep -vE "cursorScale|uiScale|fontScale|initImGui|ImGui DrawData|processFrame|INSERT KEY|Pure X11|before applying effect" | sed 's/^/    /' >> "$STAGE_LOG"; } || true
    else
        echo "  [WARN] No new vkBasalt stderr logs generated." >> "$STAGE_LOG"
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

echo "=== Scenario 6: Individual Factory Effects Boot Test ==="
for effect in fxaa cas deband smaa lut dls clarity clarityrcas crystalclear cmaa2; do
    run_stage "Boot $effect" "effects=$effect\nautoHdr=false\nenableOnLaunch=true" "$effect"
done

echo "=== Scenario 7: HDR Calibration Modes ==="
run_stage "Manual Calibration" "effects=cas\nautoHdr=true\nhdrCalibrationMode=manual\nsdrWhitePointNits=150\nhdrPeakOverride=800\nenableOnLaunch=true" "cas"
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
    echo "  [SKIP] Could not determine per-game config path from startup logs." >> "$STAGE_LOG"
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

# --- Verification ---
echo ""
echo "=== Final Verification ($WSI) ==="

# On Wayland the HDR stages must really switch the swapchain to HDR10 and build the AutoHDR pipeline,
# otherwise they pass without exercising anything (as they always do on X11, which has no HDR).
if [ "$WSI" = wayland ]; then
    if grep -q 'colorSpace=1000104008' "$STDERR_LOG" && grep -q 'AutoHdrAnalyzer initialized' "$STDERR_LOG"; then
        echo "  [OK] HDR10 swapchain and AutoHDR analyzer exercised."
    else
        echo "❌ FATAL: Wayland run never created an HDR10 swapchain with the AutoHDR analyzer."
        STAGE_FAILURES=$((STAGE_FAILURES + 1))
    fi
fi

if [ "${VALIDATION_AVAILABLE}" = false ]; then
    echo "⚠️  Khronos validation layer not installed; skipping validation checks."
    exit 0
fi

COMBINED_LOG=$(mktemp)
[ -f "$VAL_LOG" ]    && cat "$VAL_LOG"    >> "$COMBINED_LOG" || true
[ -f "$STDERR_LOG" ] && cat "$STDERR_LOG" >> "$COMBINED_LOG" || true
# VK_LOADER_DEBUG output is the only place the loader prints the layer name, and it goes to
# vkcube's stdout, not stderr. Without this the guard below fails on a perfectly clean run.
[ -f /tmp/vkcube_stdout.log ] && cat /tmp/vkcube_stdout.log >> "$COMBINED_LOG" || true

if ! grep -qi "khronos_validation" "$COMBINED_LOG"; then
  echo "WARNING: No evidence the Khronos validation layer loaded."
  echo "Checked: $VAL_LOG, $STDERR_LOG, /tmp/vkcube_stdout.log"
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
    exit 1
fi

echo "✅ All runtime transitions survived cleanly. Zero validation errors and all effects verified in logs."
