#!/bin/bash
# test_pictures.sh [BUILD_DIR] [REFERENCE_BUILD_DIR] - every native effect on black, white, saturated and detailed pictures.
#
# vkcube's own picture is mostly grey and hides mistakes in other colors. Here the layer replaces it (VKBASALT_TEST_PICTURE)
# with pictures of tools/test_picture.cpp. Checks without a reference: flat colors stay as they are, grey gets no tint, no
# broken pixels, no validation errors. With REFERENCE_BUILD_DIR all captures are also compared with that build, which needs
# the picture hook too.
#
# Runs headless with a throwaway HOME, on KWin or else on Xvfb (VKBASALT_TEST_WSI=x11|wayland). Needs -Dtools=true.
# VKBASALT_TEST_OUT=DIR keeps logs and captures. VKBASALT_TEST_EFFECTS="cas smaa" and VKBASALT_TEST_PICTURES="flat_red"
# limit the run. VKBASALT_TEST_MAX_CODES: allowed difference from the reference build (default 1). CMAA2 is
# not deterministic, there 0.1 % of the pixels may differ more.
set -uo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")" || exit 1
BUILD_DIR="$(realpath "${1:-build}")"
REFERENCE="${2:+$(realpath "$2")}"
TOOL="$BUILD_DIR/tools/vkbasalt-test-picture"
DIFF="$BUILD_DIR/tools/vkbasalt-image-diff"
for f in "$TOOL" "$DIFF"; do
    [ -x "$f" ] || { echo "$f not found, build with -Dtools=true." >&2; exit 1; }
done

WIDTH=640 HEIGHT=360
WORK="$(mktemp -d)"
OUT="${VKBASALT_TEST_OUT:-$WORK/out}"
mkdir -p "$OUT"
# shellcheck source=tools/headless_display.sh
source tools/headless_display.sh
trap 'headless_display_stop; rm -rf "$WORK"' EXIT
WSI="${VKBASALT_TEST_WSI:-auto}"
case "$WSI" in
    x11 | wayland) ;;
    *) if command -v kwin_wayland > /dev/null; then WSI=wayland; else WSI=x11; fi ;;
esac
headless_display_start "$WSI" 1280x720 || exit 1

add_layer() { # NAME BUILD_DIR
    mkdir -p "$WORK/$1"
    sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$2/src/libVkLayer_Basalt_reloaded.so\"|" \
        "$2/config/VkLayer_Basalt_reloaded.json" > "$WORK/$1/vkbasalt.json"
}
add_layer new "$BUILD_DIR"
[ -z "$REFERENCE" ] || add_layer ref "$REFERENCE"

# run LAYER DIR EFFECT COLOR_SPACE PICTURE_FILE: captures one frame as DIR/after.exr
run() {
    local layer="$1" dir="$2" effect="$3" space="$4" picture="$5" pid _
    rm -rf "$dir"
    mkdir -p "$dir/home/.config/vkBasalt-reloaded" "$dir/shot"
    printf 'effects=%s\nenableOnLaunch=true\nautoHdr=false\nfp16AutoTest=off\nscreenshotFormat=exr\nscreenshotPath=%s\n%b' \
        "$effect" "$dir/shot" "$NEUTRAL" > "$dir/home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf"
    printf 'khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG\nkhronos_validation.report_flags = error,warn\nkhronos_validation.log_filename = %s\n' \
        "$dir/validation.log" > "$dir/settings.txt"
    local envs=(
        HOME="$dir/home" ENABLE_VKBASALT_RELOADED=1 VK_IMPLICIT_LAYER_PATH="$WORK/$layer"
        VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_VALIDATE_SYNC=1 VK_LAYER_SETTINGS_PATH="$dir/settings.txt"
        VKBASALT_LOG_LEVEL=debug VKBASALT_RELOAD_TRIGGER="$dir/reload" VKBASALT_SCREENSHOT_AT_FRAME=10
    )
    [ -z "$picture" ] || envs+=(VKBASALT_TEST_PICTURE="$picture")
    [ "$space" = sdr ] || envs+=(VKBASALT_TEST_FORCE_COLORSPACE="$space")
    # shellcheck disable=SC2086 # plain option list
    env "${envs[@]}" timeout --signal=TERM --kill-after=5 30 \
        vkcube $VKCUBE_WSI_ARGS --width $WIDTH --height $HEIGHT > "$dir/log.txt" 2>&1 &
    pid=$!
    for _ in $(seq 300); do
        grep -q "Screenshot saved" "$dir/log.txt" && break
        kill -0 "$pid" 2> /dev/null || break
        sleep 0.05
    done
    kill -TERM "$pid" 2> /dev/null
    wait "$pid" 2> /dev/null
    find "$dir/shot" -name '*.exr' -exec mv {} "$dir/after.exr" \; -quit
}

# What went wrong besides the picture, empty when nothing did
run_problem() { # DIR EFFECT
    local vuids
    grep -q "created $2 effect" "$1/log.txt" || { echo "the effect was not created"; return; }
    grep -q "Test picture: replaces the game's image" "$1/log.txt" || { echo "the picture was not used"; return; }
    [ -f "$1/after.exr" ] || { echo "no capture"; return; }
    vuids="$(cat "$1/validation.log" "$1/log.txt" 2> /dev/null | grep -ohE '(VUID|SYNC-HAZARD)-[A-Za-z0-9_-]*' | sort -u | head -3 | tr '\n' ' ')"
    [ -z "$vuids" ] || echo "validation: $vuids"
}

# Grain, dithering, contrast and vibrance change flat colors on purpose. PresetApplied keeps the preset from overwriting the options.
NEUTRAL="clarityEnableDithering=false\nclarityREnableDithering=false\nclarityREnableFilmGrain=false\n"
NEUTRAL+="crystalclearEnableDithering=false\ncrystalclearEnableFilmGrain=false\ncrystalclearVibrance=0\ncrystalclearContrast=0\ncrystalclearPresetApplied=devfav\n"

# Codes of 255 a flat color may change by: rounding, plus the dithering of Deband that can't be turned off
tolerance() { # EFFECT COLOR_SPACE
    case "$1_$2" in
        # Its dithering works in linear light, where half an 8 bit step is a lot next to black
        deband_pq) echo 22 ;;
        *) echo 1.5 ;;
    esac
}

# The format depends on the display server, so ask first
run new "$OUT/probe" cas sdr ""
FORMAT="$(sed -nE 's/.*CreateSwapchainKHR RESULT=0 format=([0-9]+) .*/\1/p' "$OUT/probe/log.txt" | tail -1)"
EXTENT="$(sed -nE 's/.*CreateSwapchainKHR RESULT=0 .*extent=([0-9]+x[0-9]+) .*/\1/p' "$OUT/probe/log.txt" | tail -1)"
[ -n "$FORMAT" ] || { echo "vkcube did not run with the layer:" >&2; tail -20 "$OUT/probe/log.txt" >&2; exit 1; }
echo "Display server: $WSI, format $FORMAT, $EXTENT"

read -ra PICTURES <<< "${VKBASALT_TEST_PICTURES:-$("$TOOL" list | xargs)}"
read -ra EFFECTS <<< "${VKBASALT_TEST_EFFECTS:-fxaa smaa cmaa2 cas dls deband clarity clarityrcas crystalclear}"
declare -A PEAK=([sdr]=1 [pq]=0.75) # as PQ 1000 nits
for space in "${!PEAK[@]}"; do
    for picture in "${PICTURES[@]}"; do
        "$TOOL" make "$picture*${PEAK[$space]}" "$FORMAT" "$EXTENT" "$WORK/${space}_$picture" \
            || { echo "cannot make $picture" >&2; exit 1; }
    done
done

PASSED=0 FAILED=0
for effect in "${EFFECTS[@]}"; do
    for space in sdr pq; do
        for picture in "${PICTURES[@]}"; do
            name="${effect}_${space}_$picture"
            run new "$OUT/new/$name" "$effect" "$space" "$WORK/${space}_$picture"
            problem="$(run_problem "$OUT/new/$name" "$effect")"
            [ -n "$problem" ] || problem="$("$TOOL" check "$picture*${PEAK[$space]}" "$OUT/new/$name/after.exr" "$(tolerance "$effect" "$space")")"
            if [ -z "$problem" ] && [ -n "$REFERENCE" ]; then
                run ref "$OUT/ref/$name" "$effect" "$space" "$WORK/${space}_$picture"
                problem="$(run_problem "$OUT/ref/$name" "$effect")"
                if [ -n "$problem" ]; then
                    problem="reference: $problem"
                else
                    limits=(--max-code-diff "${VKBASALT_TEST_MAX_CODES:-1}")
                    [ "$effect" != cmaa2 ] || limits+=(--max-differing 0.1)
                    problem="$("$DIFF" "$OUT/ref/$name/after.exr" "$OUT/new/$name/after.exr" "${limits[@]}")" && problem=""
                fi
            fi
            if [ -z "$problem" ]; then
                PASSED=$((PASSED + 1))
            else
                FAILED=$((FAILED + 1))
                echo "❌ $name: $problem"
            fi
        done
    done
    echo "  $effect done"
done

echo ""
if [ "$FAILED" -gt 0 ]; then
    echo "❌ Pictures: $FAILED of $((PASSED + FAILED)) failed"
    exit 1
fi
echo "✅ Pictures: all $PASSED passed"
