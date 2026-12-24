#!/bin/bash
# ci_smoke_test.sh [BUILD_DIR] - start vkcube once per config and check that the layer loads and nothing crashes.
#
# Quicker and simpler than test_runtime_transitions.sh: every config gets a fresh process and no validation layer runs, so
# problems that only show at startup or that validation hides are found. Runs on a private Xvfb with a throwaway HOME.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
# shellcheck source=tools/headless_display.sh
source tools/headless_display.sh
BUILD_DIR="$(realpath "${1:-build}")"
LIB="$BUILD_DIR/src/libVkLayer_Basalt_reloaded.so"
MANIFEST="$BUILD_DIR/config/VkLayer_Basalt_reloaded.json"
for f in "$LIB" "$MANIFEST"; do
    [ -f "$f" ] || { echo "$f not found, build first." >&2; exit 1; }
done

WORK="$(mktemp -d)"
trap 'headless_display_stop; rm -rf "$WORK"' EXIT
mkdir -p "$WORK/layer" "$WORK/runtime"
chmod 700 "$WORK/runtime"
sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$LIB\"|" "$MANIFEST" > "$WORK/layer/vkbasalt.json"
export XDG_RUNTIME_DIR="$WORK/runtime"
export VK_IMPLICIT_LAYER_PATH="$WORK/layer"
export ENABLE_VKBASALT_RELOADED=1
export VKBASALT_RELOAD_TRIGGER="$WORK/reload"
headless_display_start x11 1920x1080

FAILURES=0

# smoke NAME SECONDS CONFIG: vkcube has to run until the timeout ends it
smoke() {
    local name="$1" seconds="$2" config="$3" status=0 log="$WORK/smoke.log"
    rm -rf "${WORK:?}/home"
    mkdir -p "$WORK/home/.config/vkBasalt-reloaded"
    printf '%s\nenableOnLaunch=true\n' "$config" > "$WORK/home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf"
    # shellcheck disable=SC2086 # plain option list
    HOME="$WORK/home" timeout "$seconds" vkcube $VKCUBE_WSI_ARGS > "$log" 2>&1 || status=$?
    if [ "$status" -ne 124 ]; then
        echo "FAIL: $name: vkcube ended by itself with exit code $status"
    elif ! grep "vkBasalt" "$log" > /dev/null; then
        echo "FAIL: $name: the layer did not load"
    elif grep "vkBasalt err" "$log" > /dev/null; then
        echo "FAIL: $name: the layer reported errors"
    else
        echo "PASS: $name"
        return
    fi
    tail -n 40 "$log"
    FAILURES=$((FAILURES + 1))
}

ALL_EFFECTS="effects=fxaa:smaa:cmaa2:deband:dls:cas:clarity:clarityrcas:crystalclear
scopesEnabled=true
casSharpness=0.5
clarityStrength=0.6
debandRange=16.0
dlsSharpen=0.5
cmaa2QualityPreset=2"

smoke "CMAA2 (compute)" 3 "effects=cmaa2
cmaa2QualityPreset=2
autoHdr=false"
smoke "CrystalClear (fragment)" 3 "effects=crystalclear
autoHdr=false"
VKBASALT_FORCE_HDR_PGO=1 smoke "All effects, HDR and scopes" 5 "$ALL_EFFECTS
autoHdr=true
hdrCalibrationMode=manual
sdrWhitePointOverride=203
hdrPeakOverride=1000"
smoke "All effects, SDR" 5 "$ALL_EFFECTS
autoHdr=false
hdrCalibrationMode=off"
smoke "No effects" 3 "effects=
autoHdr=false"
smoke "Depth capture" 3 "effects=cas
depthCapture=on
autoHdr=false"

if [ "$FAILURES" -gt 0 ]; then
    echo "$FAILURES smoke test(s) failed"
    exit 1
fi
echo "All smoke tests passed"
