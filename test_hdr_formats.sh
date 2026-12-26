#!/bin/bash
# test_hdr_formats.sh [BUILD_DIR] - check every SDR and HDR swapchain format a game can use, with every way the layer can show it.
#
# tools/hdr_client.cpp plays the game: it shows known levels, and the layer's capture is compared with calculated ones. Runs on
# a private headless KWin with a throwaway HOME. That KWin has no HDR output, so the display is spoofed (VKBASALT_TEST_DISPLAY).
# The client's copy is named like Wine's loader, because KWin's limits and the way around them only apply to Wine games.
# Needs a build with -Dtools=true. VKBASALT_TEST_OUT=DIR keeps the logs and captures. VKBASALT_TEST_JOBS: how many cases
# run at once, each on its own KWin, see tools/test_shards.sh.
set -uo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")" || exit 1
BUILD_DIR="$(realpath "${1:-build}")"
CLIENT="$BUILD_DIR/tools/vkbasalt-hdr-client"
[ -x "$CLIENT" ] || { echo "$CLIENT not found, build with -Dtools=true." >&2; exit 1; }
command -v kwin_wayland >/dev/null || { echo "[SKIP] HDR format tests need kwin_wayland"; exit 0; }
# shellcheck source=tools/test_shards.sh
source tools/test_shards.sh
run_shards "HDR formats" ./test_hdr_formats.sh "$BUILD_DIR"

WORK="$(mktemp -d)"
OUT="${VKBASALT_TEST_OUT:-$WORK/out}"
mkdir -p "$OUT" "$WORK/layer"
# shellcheck source=tools/headless_display.sh
source tools/headless_display.sh
trap 'headless_display_stop; rm -rf "$WORK"' EXIT
headless_display_start wayland 1280x720 || exit 1

sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$BUILD_DIR/src/libVkLayer_Basalt_reloaded.so\"|" \
    "$BUILD_DIR/config/VkLayer_Basalt_reloaded.json" > "$WORK/layer/vkbasalt.json"
GAME="$WORK/hdr-client-wine64-preloader"
cp "$CLIENT" "$GAME"

DISPLAY_PEAK=250 DISPLAY_WHITE=78 # real nits
PEAK=801                          # the same peak in the image's nits, 250 / 78 * 250
WHITE=250
PASSED=0 FAILED=0

# run_game NAME CONFIG TARGET CLIENT_ARGS...   (TARGET: Auto HDR color space to force, or empty)
run_game() {
    local name="$1" config="$2" target="$3"
    shift 3
    DIR="$OUT/$name"
    rm -rf "$DIR"
    mkdir -p "$DIR/home/.config/vkBasalt-reloaded" "$DIR/shot"
    # REFERENCE: white of KDE's HDR calibration, "none" for a desktop that was never calibrated
    [ "${REFERENCE:-250}" = none ] \
        || printf '[Windows_HDR]\nMaxLuminance=250\nReference=%s\n' "${REFERENCE:-250}" > "$DIR/home/.config/kwinrc"
    printf 'enableOnLaunch=true\nfp16AutoTest=off\nautoHdr=on\nhdrAdaptive=false\nscreenshotFormat=exr\nscreenshotPath=%s\n%b' \
        "$DIR/shot" "$config" > "$DIR/home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf"
    printf 'khronos_validation.debug_action = VK_DBG_LAYER_ACTION_LOG_MSG\nkhronos_validation.report_flags = error,warn\nkhronos_validation.log_filename = %s\n' \
        "$DIR/validation.log" > "$DIR/settings.txt"
    env HOME="$DIR/home" XDG_CURRENT_DESKTOP=KDE ENABLE_VKBASALT_RELOADED=1 VK_IMPLICIT_LAYER_PATH="$WORK/layer" \
        VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_VALIDATE_SYNC=1 VK_LAYER_SETTINGS_PATH="$DIR/settings.txt" \
        VKBASALT_LOG_LEVEL=debug VKBASALT_RELOAD_TRIGGER="$DIR/reload" VKBASALT_SCREENSHOT_AT_FRAME="${SHOT_FRAME:-30}" \
        VKBASALT_TEST_DISPLAY="${SPOOFED:-$DISPLAY_PEAK,$DISPLAY_WHITE}" ${target:+VKBASALT_TEST_AUTOHDR_TARGET="$target"} \
        timeout --kill-after=5 60 "$GAME" run "$@" > "$DIR/log.txt" 2>&1
    STATUS=$?
    echo "$STATUS" > "$DIR/status" # for runs in the background
}

report() { # NAME PROBLEM
    if [ -z "$2" ]; then
        PASSED=$((PASSED + 1))
        echo "  [OK] $1"
    else
        FAILED=$((FAILED + 1))
        echo "❌ $1: $2"
    fi
}

# What went wrong in the last run besides the picture, empty when nothing did
run_problem() {
    local vuids
    grep -q "vkBasalt" "$DIR/log.txt" || { echo "the layer did not load"; return; }
    [ "$STATUS" -eq 0 ] || { echo "exit status $STATUS, $(grep -m1 'hdr-client:' "$DIR/log.txt")"; return; }
    vuids="$(cat "$DIR/validation.log" "$DIR/log.txt" 2>/dev/null | grep -ohE '(VUID|SYNC-HAZARD)-[A-Za-z0-9_-]*' | sort -u | head -3 | tr '\n' ' ')"
    [ -z "$vuids" ] || echo "validation: $vuids"
}

# picture NAME SOURCE OUTPUT PEAK CONFIG [TARGET] [CLIENT_OPTION]
picture() {
    local name="$1" source="$2" output="$3" peak="$4" problem shot result encoded
    my_case || return 0
    run_game "$name" "$5" "${6:-}" ${7:+"$7"} "$source:${FRAMES:-45}"
    problem="$(run_problem)"
    if [ -z "$problem" ]; then
        encoded=no
        # Of the last swapchain. Its color space is no proof, a Wine game can ask for the same one.
        [ "$(awk '/is encoded for the display/ { e = "yes" } /CreateSwapchainKHR RESULT=0/ { last = e; e = "" } END { print last }' "$DIR/log.txt")" = yes ] && encoded=yes
        shot="$(find "$DIR/shot" -name '*.exr' | head -1)"
        if [ "$encoded" != "$([ "$output" = display ] && echo yes || echo no)" ]; then
            problem="wrong output: encoded for the display = $encoded"
        elif [ -z "${SPOOFED:-}" ] && [ "$(grep -c "CreateSwapchainKHR RESULT=0" "$DIR/log.txt")" -ne 1 ]; then
            problem="the swapchain was replaced although nothing changed"
        elif [[ "$5" = *effects=cas* && "$output" =~ ^(display|pq|scrgb|fp16)$ && ! "$name" =~ (_normal_off|_not_merged|^sdr8_to_scrgb)$ ]] \
            && ! grep -q "converts to HDR" "$DIR/log.txt"; then
            problem="the effect did not write the HDR output itself"
        elif [ -z "$shot" ]; then
            problem="no capture"
        elif ! result="$("$CLIENT" check "$source" "$output" "$peak" "$WHITE" "$shot")"; then
            problem="$result"
        fi
    fi
    report "$name" "$problem"
}

BASE="hdrPeakOverride=$PEAK\nsdrWhitePointOverride=$WHITE\nhdrAdaptiveMidtoneRange=0\nhdrHighlightRollOff=clip\n"
NORMAL="${BASE}hdrDisplayFormat=false\n"

echo "=== SDR to HDR ==="
for source in sdr8 sdr8srgb sdr10r; do
    picture "${source}_to_display" $source display $PEAK "${BASE}effects=\n"
    picture "${source}_to_display_merged" $source display $PEAK "${BASE}effects=cas\n"
    picture "${source}_to_pq" $source pq $PEAK "${NORMAL}effects=\n"
    picture "${source}_to_pq_merged" $source pq $PEAK "${NORMAL}effects=cas\n"
done
picture sdr10_to_pq sdr10 pq $PEAK "${NORMAL}effects=\n"
picture sdr10_to_pq_merged sdr10 pq $PEAK "${NORMAL}effects=cas\n"
# Without a file the LUT changes nothing. The effect does its lookup and the HDR output in one shader.
picture sdr8_to_display_lut sdr8 display $PEAK "${BASE}effects=cas:lut\n"
picture sdr8_to_pq_lut sdr8 pq $PEAK "${NORMAL}effects=cas:lut\n"
picture sdr10_to_pq_lut sdr10 pq $PEAK "${NORMAL}effects=cas:lut\n"
# The other targets are only picked when the surface offers nothing better
picture sdr8_to_scrgb sdr8 scrgb $PEAK "${NORMAL}effects=cas\n" 1000104002
picture sdr8_to_hlg sdr8 hlg $PEAK "${NORMAL}effects=cas\n" 1000104010
picture sdr8_to_bt2020linear sdr8 bt2020linear $PEAK "${NORMAL}effects=cas\n" 1000104007
picture sdr8_to_p3linear sdr8 p3linear $PEAK "${NORMAL}effects=cas\n" 1000104003

echo "=== Automatic white point ==="
# The reference white of KDE's calibration, 203 without one. Peak in the image's nits: 250 / 78 * reference. The white of SDR
# games only goes up to the geometric mean of the two: sqrt(reference * peak).
WHITE_AUTO="hdrAdaptiveMidtoneRange=0\neffects=cas\n"
REFERENCE=180 WHITE=180 picture white_calibrated sdr8 display 322.3 "$WHITE_AUTO"
REFERENCE=none WHITE=203 picture white_not_calibrated sdr8 pq 363.4 "$WHITE_AUTO"
REFERENCE=180 WHITE=300 picture white_manual sdr8 display 322.3 "${WHITE_AUTO}sdrWhitePointOverride=300\n"
REFERENCE=180 WHITE=180 picture white_zero sdr8 display 322.3 "${WHITE_AUTO}sdrWhitePointOverride=0\n"
# Relative to the automatic one, so it follows the calibration: 150 % of 180
REFERENCE=180 WHITE=270 picture white_percent sdr8 display 322.3 "${WHITE_AUTO}sdrWhitePointOverride=150%\n"
REFERENCE=none WHITE=101.5 picture white_percent_not_calibrated sdr8 pq 363.4 "${WHITE_AUTO}sdrWhitePointOverride=50%\n"
# Values of older versions only count in native HDR games: 203 / 203 is no gain, 220 would be the default
REFERENCE=180 WHITE=180 picture white_old_value sdr8 display 322.3 "${WHITE_AUTO}sdrWhitePointNits=300\n"
picture white_old_value_native pq display $PEAK \
    "hdrPeakOverride=$PEAK\nhdrHighlightRollOff=clip\n${WHITE_AUTO}hdrCalibrationMode=manual\nsdrWhitePointNits=203\n"

echo "=== Native HDR ==="
for source in pq scrgb; do
    for mode in passthrough manual off; do
        # 203 is no gain, so all modes have to show the same levels
        config="${BASE}effects=\nhdrCalibrationMode=$mode\nsdrWhitePointOverride=203\n"
        picture "${source}_to_display_$mode" $source display $PEAK "$config"
    done
    picture "${source}_to_display_effect" $source display $PEAK "${BASE}effects=cas\n"
    picture "${source}_to_display_lut" $source display $PEAK "${BASE}effects=cas:lut\n"
    picture "${source}_normal" $source $source $PEAK "${NORMAL}effects=\n"
    picture "${source}_normal_effect" $source $source $PEAK "${NORMAL}effects=cas\n"
    picture "${source}_normal_off" $source $source 10000 "${NORMAL}effects=cas\nhdrCalibrationMode=off\n"
    picture "${source}_to_display_merged_off" $source display $PEAK "${BASE}effects=cas\nhdrCalibrationMode=off\n"
    picture "${source}_to_display_not_merged" $source display $PEAK "${BASE}effects=fxaa:cas\nhdrMergeOutput=false\n"
done
# Float without an HDR color space. Only without the display encoding, which hides that combination from Wine games.
picture fp16_normal fp16 fp16 $PEAK "${NORMAL}effects=\n"
picture fp16_normal_effect fp16 fp16 $PEAK "${NORMAL}effects=cas\n"
picture fp16_normal_off fp16 fp16 10000 "${NORMAL}effects=cas\nhdrCalibrationMode=off\n"
for source in fp16 sdr10; do
    my_case || continue
    run_game "${source}_hidden" "${BASE}effects=\n" "" $source:10
    report "${source}_hidden" "$([ "$STATUS" -eq 77 ] || echo "the format is still offered")"
done
# Never encoded for the display
for source in hlg bt2020linear p3linear; do
    picture "${source}_normal" $source $source $PEAK "${BASE}effects=\n"
    picture "${source}_normal_effect" $source $source $PEAK "${BASE}effects=cas\n"
done

echo "=== HDR debug pattern ==="
# It has to show its own nits in every game, whatever the calibration does
pattern() { # NAME SOURCE OUTPUT PEAK CONFIG
    local problem shot result
    my_case || return 0
    VKBASALT_TEST_HDR_DEBUG_EVERY=30 SHOT_FRAME=50 run_game "$1" "$5" "" "$2:58"
    problem="$(run_problem)"
    shot="$(find "$DIR/shot" -name '*.exr' | head -1)"
    [ -n "$shot" ] || problem="${problem:-no capture}"
    [ -n "$problem" ] || result="$("$CLIENT" check-pattern "$3" "$4" "$shot")" || problem="$result"
    report "$1" "$problem"
}
for source in sdr8 sdr8srgb sdr10r pq scrgb; do
    output=$source
    [[ $source = sdr* ]] && output=pq
    pattern "pattern_${source}_to_display" $source display $PEAK "${BASE}effects=cas\n"
    pattern "pattern_${source}_normal" $source $output 10000 "${NORMAL}effects=\n"
done
pattern pattern_hlg hlg hlg 1000 "${BASE}effects=\n"

echo "=== Screenshots before the effects ==="
# The picture without effects has to be the game's own whatever the chain does with its image. cas is the reference, it only
# reads it. CMAA2 writes into it, and so does every third effect.
DIFF="$BUILD_DIR/tools/vkbasalt-image-diff"
for source in sdr8 pq scrgb; do
    my_case || continue # all four together, they are compared with each other
    reference=""
    for effects in cas cmaa2 cas:cmaa2 cas:fxaa:cas; do
        name="before_${source}_${effects//:/_}"
        run_game "$name" "${BASE}screenshotBeforeAfter=true\neffects=$effects\n" "" $source:45
        problem="$(run_problem)"
        shot="$(find "$DIR/shot" -name '*_before_*.exr' | head -1)"
        [ -n "$shot" ] || problem="${problem:-no capture}"
        if [ -z "$problem" ] && [ $source != sdr8 ]; then
            result="$("$CLIENT" check $source $source 10000 "$WHITE" "$shot")" || problem="$result"
        fi
        if [ -z "$problem" ] && [ -n "$reference" ]; then
            result="$("$DIFF" "$reference" "$shot" --max-code-diff 0)" || problem="$result"
        fi
        reference="${reference:-$shot}"
        report "$name" "$problem"
    done
done

echo "=== Games in Wine versions that describe HDR surfaces themselves ==="
for wine in --wine --wine-fallback; do
    # Wine stays out of it, because the layer hides the entries it looks for
    for source in scrgb pq; do
        picture "$source$wine" $source display $PEAK "${BASE}effects=cas\n" "" $wine
        picture "$source$wine-off" $source display $PEAK "${BASE}effects=cas\nhdrCalibrationMode=off\n" "" $wine
        picture "$source$wine-owned" $source $source $PEAK "${NORMAL}effects=cas\n" "" $wine
    done
    picture "sdr10r$wine" sdr10r display $PEAK "${BASE}effects=cas\n" "" $wine
done

echo "=== Format changes while the game runs ==="
ALL="sdr8:14 scrgb:14 sdr10r:14 pq:14 sdr8srgb:14 hlg:14 scrgb:14 bt2020linear:14 pq:14"
for mode in passthrough off; do
    for effects in "" cas cmaa2:cas; do
        for client in "" --dxvk; do
            my_case || continue
            # shellcheck disable=SC2086 # option lists
            run_game "changes_${mode}_${effects/:/_}${client#--}" "effects=$effects\nhdrCalibrationMode=$mode\nhdrAdaptive=true\n" "" $client $ALL
            report "changes, $mode, effects '$effects'${client:+, like DXVK}" "$(run_problem)"
        done
        for wine in --wine --wine-fallback; do
            my_case || continue
            run_game "changes_${mode}_${effects/:/_}$wine" "effects=$effects\nhdrCalibrationMode=$mode\nhdrAdaptive=true\n" "" \
                --dxvk $wine sdr8:14 scrgb:14 sdr8:14 pq:14 scrgb:14 sdr10r:14
            report "changes, $mode, effects '$effects', $wine" "$(run_problem)"
        done
    done
done

if my_case; then
    run_game changes_normal "effects=cas\nhdrDisplayFormat=false\n" "" --dxvk sdr8:14 fp16:14 scrgb:14 fp16:14 pq:14 sdr8:14
    report "changes, not encoded for the display" "$(run_problem)"
fi

echo "=== The display changes while the game runs ==="
# The layer waits until a change is stable for half a second. The peak is automatic here, reference 250 is SDR white.
AUTO="sdrWhitePointOverride=$WHITE\nhdrAdaptiveMidtoneRange=0\nhdrHighlightRollOff=clip\neffects=cas\n"
auto_peak() { # DISPLAY_PEAK, for $source: SDR games stay below it, see autoHdrPeak
    if [ "$source" = sdr8 ]; then awk -v p="$1" -v w="$WHITE" 'BEGIN { print sqrt(p * w) }'; else echo "$1"; fi
}
for source in sdr8 scrgb pq; do
    # Brighter desktop: 250 / 125 * 250. Then a dimmer one: 250 / 50 * 250
    FRAMES=170 SHOT_FRAME=150 SPOOFED="250,78 250,125@25" picture "brighter_$source" $source display "$(auto_peak 500)" "$AUTO"
    FRAMES=170 SHOT_FRAME=150 SPOOFED="250,78 250,50@25" picture "dimmer_$source" $source display "$(auto_peak 1250)" "$AUTO"
    # Moved to a display without HDR: an SDR game is shown as it is, an HDR game goes back to the normal format, capped at KDE's
    # limit. And from there to an HDR one.
    output=$source white=$WHITE peak=250
    [ $source = sdr8 ] && white=100 peak=100 # captures of SDR images have white at 100 nits, and nothing brighter
    WHITE=$white FRAMES=170 SHOT_FRAME=150 SPOOFED="250,78 0,0@25" picture "to_sdr_display_$source" $source "$output" $peak "$AUTO"
    FRAMES=170 SHOT_FRAME=150 SPOOFED="0,0 250,78@25" picture "to_hdr_display_$source" $source display "$(auto_peak $PEAK)" "$AUTO"
done

echo "=== Options change while the game runs ==="
for client in --dxvk --wine --wine-fallback; do
    for first in true false; do
        my_case || continue
        name="options_${client#--}_$first"
        [ $client = --dxvk ] && extra="" || extra="--dxvk"
        # shellcheck disable=SC2086 # option list
        run_game "$name" "effects=cas\nhdrDisplayFormat=$first\n" "" --until "$OUT/$name/changed" $client $extra ${SOURCE:-scrgb}:30 &
        game=$!
        DIR="$OUT/$name"
        for change in "hdrDisplayFormat=false" "hdrDisplayFormat=true" "hdrCalibrationMode=off" "hdrCalibrationMode=manual" \
            "effects=" "hdrDisplayFormat=false\neffects=cmaa2:cas" "hdrDisplayFormat=true\neffects=cas"; do
            sleep 0.5
            printf 'enableOnLaunch=true\nfp16AutoTest=off\nautoHdr=on\n%b\n' "$change" \
                > "$DIR/home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf"
            touch "$DIR/reload"
        done
        sleep 1 # some frames with the last change
        touch "$DIR/changed"
        wait $game
        STATUS="$(cat "$DIR/status")"
        problem="$(run_problem)"
        [ "$(grep -c "Rebuilding effects" "$DIR/log.txt")" -ge 5 ] || problem="${problem:-the options were not applied}"
        report "$name" "$problem"
    done
done

echo "=== Scopes ==="
# scopes NAME SOURCE VKFORMAT PICTURE SCOPE_SOURCE LEVEL CONFIG: opens the scopes over a flat picture and compares the level they
# measure. SCOPE_SOURCE: 0 = output, 1 = game. One step of their scale is up to 4 %.
scopes() {
    local name="scopes_$1" problem level
    my_case || return 0
    "$BUILD_DIR/tools/vkbasalt-test-picture" make "$4" "$3" 640x360 "$WORK/$name.raw" > /dev/null
    VKBASALT_TEST_PICTURE="$WORK/$name.raw" VKBASALT_TEST_LOG_WIDGETS=1 VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=10 \
        VKBASALT_TEST_OVERLAY_TAB=1 VKBASALT_TEST_SCOPE_SOURCE="$5" \
        run_game "$name" "$7" "" --size 640x360 "$2:120"
    problem="$(run_problem)"
    level="$(grep "Test text: Scope levels" "$DIR/log.txt" | tail -1 | sed 's/.*highest \([0-9.]*\).*/\1/')"
    if [ -z "$problem" ]; then
        if [ -z "$level" ]; then
            problem="no measurement"
        elif ! awk -v a="$level" -v b="$6" 'BEGIN { exit !(a > b * 0.96 && a < b * 1.04) }'; then
            problem="measured $level instead of $6"
        elif grep -q "Appended HDR Output Effect" "$DIR/log.txt"; then
            problem="the scopes changed the chain"
        fi
    fi
    report "$name" "$problem"
}
scopes white_output sdr8 44 flat_white 0 $PEAK "${BASE}effects=cas\n"
scopes white_output_pq sdr8 44 flat_white 0 $PEAK "${NORMAL}effects=cas\n"
scopes white_output_srgb sdr8srgb 50 flat_white 0 $PEAK "${BASE}effects=cas\n"
scopes white_game sdr8 44 flat_white 1 $WHITE "${BASE}effects=cas\n"
scopes white_game_srgb sdr8srgb 50 flat_white 1 $WHITE "${BASE}effects=cas\n"
scopes grey_game sdr8 44 flat_grey 1 53.5 "${BASE}effects=cas\n"
# Without HDR output the scale is in percent of white
scopes white_sdr sdr8 44 flat_white 0 100 "autoHdr=off\neffects=cas\n"
scopes grey_sdr sdr8 44 flat_grey 0 21.4 "autoHdr=off\neffects=cas\n"
# PQ code 0.5 is 92 nits, scRGB 1.0 is 80
scopes pq_output pq 64 "flat_white*0.5" 0 92.2 "${BASE}effects=cas\n"
scopes pq_game pq 64 "flat_white*0.5" 1 92.2 "${BASE}effects=cas\n"
scopes scrgb_output scrgb 97 flat_white 0 80 "${BASE}effects=cas\n"
scopes scrgb_game scrgb 97 flat_white 1 80 "${BASE}effects=cas\n"

echo "=== Colors of the overlay ==="
# overlay NAME SOURCE OUTPUT WHITE CONFIG [TARGET]: the overlay's background has to have the same color in every format, with
# white at the desktop's. An opaque color that the picture behind it does not have.
overlay() {
    local name="overlay_$1" problem shot result
    my_case || return 0
    VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=10 SHOT_FRAME="${SHOT_FRAME:-60}" \
        run_game "$name" "${5}themeBg=905030\nthemeBgAlpha=1.0\n" "${6:-}" "$2:${FRAMES:-75}"
    problem="$(run_problem)"
    shot="$(find "$DIR/shot" -name '*.exr' | head -1)"
    [ -n "$shot" ] || problem="${problem:-no capture}"
    [ -n "$problem" ] || result="$("$CLIENT" check-overlay "$3" "$4" 905030 "$shot")" || problem="$result"
    report "$name" "$problem"
}
overlay sdr sdr8 sdr8 100 "autoHdr=off\neffects=cas\n" # captures of SDR images have white at 100 nits
overlay sdr8_to_display sdr8 display $WHITE "${BASE}effects=cas\n"
overlay sdr8_to_pq sdr8 pq $WHITE "${NORMAL}effects=cas\n"
overlay sdr8_to_hlg sdr8 hlg $WHITE "${NORMAL}effects=cas\n" 1000104010
overlay sdr8_to_bt2020linear sdr8 bt2020linear $WHITE "${NORMAL}effects=cas\n" 1000104007
overlay sdr8_to_p3linear sdr8 p3linear $WHITE "${NORMAL}effects=cas\n" 1000104003
for source in pq scrgb; do
    overlay "${source}_to_display" $source display $WHITE "${BASE}effects=cas\n"
    overlay "${source}_normal" $source $source $WHITE "${NORMAL}effects=cas\n"
    REFERENCE=none overlay "${source}_not_calibrated" $source $source 203 "${NORMAL}effects=cas\n"
    # The desktop's brightness changes while the overlay is open: 100 % and 0 %
    FRAMES=170 SHOT_FRAME=150 SPOOFED="167,21 167,65@25" overlay "${source}_brighter" $source display $WHITE "effects=cas\n"
    FRAMES=170 SHOT_FRAME=150 SPOOFED="167,21 167,3@25" overlay "${source}_dimmer" $source display $WHITE "effects=cas\n"
done

echo "=== The overlay stays as it is when the swapchain is replaced ==="
# The normal client passes the old swapchain along, the one like DXVK destroys it first
for client in "" --dxvk; do
    my_case || continue
    name="overlay_state${client#-}"
    # Headless KWin is slow with a game that waits for every present
    [ -n "$client" ] && frames=40 || frames=120
    # shellcheck disable=SC2086 # no argument when empty
    VKBASALT_TEST_LOG_WIDGETS=1 VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=10 VKBASALT_TEST_OVERLAY_TAB=1 \
        VKBASALT_TEST_CLOSE_SECTION=Brightness \
        run_game "$name" "${BASE}effects=cas\n" "" $client sdr8:$frames pq:$frames sdr8:$frames
    problem="$(run_problem)"
    if [ -z "$problem" ]; then
        # Swapchains, those that showed the tab with the section closed, and with it open
        read -r swapchains closed open < <(awk '
            /CreateSwapchainKHR RESULT=0/ { n++ }
            /Test text: Brightness: closed/ { c[n] = 1 }
            /Test text: Brightness: open/ { o[n] = 1 }
            END { print n + 0, length(c), length(o) }' "$DIR/log.txt")
        [ "$swapchains" -ge 3 ] && [ "$closed" = "$swapchains" ] && [ "$open" = 0 ] \
            || problem="of $swapchains swapchains the section was closed in $closed and open in $open"
    fi
    report "$name" "$problem"
done

finish_cases "HDR formats"
