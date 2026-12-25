#!/bin/bash
# test_perf.sh - Per effect performance benchmark and image capture for vkBasalt-reloaded.
#
# Runs vkcube once per test case with only that case's effect chain and reports:
#   gpu_ms   median GPU time of the effect chain from the layer's own timestamp queries (effectTiming)
#   static   RADV compiler statistics for the shaders the case added over an empty chain baseline:
#            VALU, total instructions, max VGPRs and inverse throughput (summed over all passes).
#
# Static stats are deterministic for a given driver, so they are the regression gate. GPU ms depends on
# clocks and system load; treat it as informational unless --ms-tolerance is given.
# With --capture, each case instead saves EXR before/after screenshots of one fixed frame for pixel exact
# comparison between builds (vkbasalt-image-diff, built with -Dtools=true). Static stats are still
# collected, gpu_ms is not.
# The user's config is never touched: every run uses a throwaway HOME.
#
# Two ways to run:
#   ./test_perf.sh                 interactive: asks what to test (when run from a terminal without arguments)
#   ./test_perf.sh [options] ...   scripted: everything comes from flags, nothing is asked
#
# Selecting what to test (combinable):
#   --all                 the default matrix: every native effect at defaults, per quality level where it has one
#   --matrix LIST         comma separated effects; generates each effect's full matrix from its source:
#                         every quality level, every preset of its preset table, one case with every off by
#                         default feature switched on, and every value of small Int ranges (e.g. blend modes)
#   --effects LIST        comma separated effects, one case each; chain several with '+'
#                         e.g. --effects cas,smaa+crystalclear
#   --cases-file FILE     case strings, one per line ('#' starts a comment)
#   case ...              full case strings  name:effect[:key=value,key=value...]
#                         e.g. cc_ultra:crystalclear:crystalclearQualityLevel=Ultra
#                              aa_chain:smaa+crystalclear
#   Without any selection in scripted mode, --all is used.
#
# Options:
#   --set KEY=VALUE       extra config key for every case (repeatable), e.g. --set crystalclearContrast=0
#   --hdr MODE            run the effects' HDR path: pq, hlg or scrgb (VKBASALT_TEST_FORCE_COLORSPACE).
#                         vkcube stays SDR, so the image looks wrong but is deterministic and the HDR shader
#                         variant is what gets measured. Case names get an @MODE suffix.
#   --fp16 on|off         force the FP16 (on) or FP32 (off) shader variants through VKBASALT_FP16, so both
#                         can be measured on one build. Default: the layer decides (FP16 where supported).
#                         'on' adds an @fp16 suffix to case names; 'off' keeps plain names, comparable with
#                         builds that had no FP16 variants.
#   --capture DIR         save EXR before/after screenshots per case into DIR/<case>/ instead of timing
#   --capture-frame N     frame to capture (default: 300)
#   --build-dir DIR       build directory with src/ and config/ (default: build)
#   --width N --height N  requested swapchain size (default: 3840x2160)
#   --duration S          seconds per case, upper bound for --capture (default: 10)
#   --out FILE            write results as CSV
#   --compare FILE        compare against a previous CSV; exits 1 when a static metric regresses
#   --tolerance PCT       allowed static metric increase in percent (default: 0)
#   --ms-tolerance PCT    also fail when gpu_ms regresses by more than PCT percent (off by default)
#   --keep-logs DIR       keep per case logs in DIR
#   --wsi x11|wayland     window system for vkcube (default: x11). wayland runs on a private headless KWin and is
#                         the only way to get a real HDR10 swapchain (add --set autoHdr=on); x11 runs on Xvfb
#   --visible             run vkcube on the current desktop instead of a private headless server
#   --list                print the native effects and the default matrix, then exit
#   -i, --interactive     force the interactive prompts
#   -h, --help            show this help
#
# Examples:
#   ./test_perf.sh --effects crystalclear --set crystalclearQualityLevel=High --out build/perf_baseline.csv
#   ./test_perf.sh --effects crystalclear --set crystalclearQualityLevel=High --compare build/perf_baseline.csv
#   ./test_perf.sh --matrix crystalclear --hdr pq --out build/perf_pq.csv
#   ./test_perf.sh --matrix crystalclear --capture build/cap_before
#   build/tools/vkbasalt-image-diff build/cap_before build/cap_after
#   ./test_perf.sh --list --matrix crystalclear      show the generated cases without running anything
#
# Notes:
#   By default vkcube runs on its own Xvfb server sized to the requested resolution (tools/headless_display.sh):
#   nothing appears on the desktop, focus is never stolen, and the compositor cannot clamp the window.
#   Rendering stays on the GPU; presentation becomes a CPU copy, which lowers the frame rate, so with automatic
#   clocks gpu_ms reads high. Pin clocks (see below) or use --visible for timing; static stats and captures
#   are unaffected.
#   Static stats need the RADV driver (RADV_DEBUG=shaderstats). Other drivers report gpu_ms only.
#   The compositor may clamp the window (e.g. display scaling); the script warns when the swapchain extent
#   differs from the request. For stable gpu_ms pin the clocks first, e.g. as root:
#     echo high > /sys/class/drm/card1/device/power_dpm_force_performance_level
#   Cases containing crystalclear mark the preset as already applied so per case keys are not overwritten
#   by the preset baseline. A case that sets crystalclearPreset applies that preset instead (and its own
#   keys are then overwritten by it).

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

BUILD_DIR="build"
WIDTH=3840
HEIGHT=2160
DURATION=10
OUT_CSV=""
COMPARE_CSV=""
TOLERANCE=0
MS_TOLERANCE=""
KEEP_LOGS=""
VISIBLE=0
PERF_WSI=x11
HDR_MODE=""
FP16_MODE=""
CAPTURE_DIR=""
CAPTURE_FRAME=300
CAPTURE_WRITE_BUDGET=90 # seconds the screenshot writer may take after the capture frame
INTERACTIVE=""
LIST_ONLY=0
WANT_ALL=0
CASES=()
GLOBAL_KEYS=()

usage() { sed -n '2,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; }

# Native effect names straight from the factory table, so the list never drifts from the code.
native_effects() {
    local list
    list="$(sed -n '/builtinEffects = {/,/^    };/p' src/effect_registry.cpp 2>/dev/null | grep -oE '^\s*\{"[a-z0-9]+",' | grep -oE '[a-z0-9]+' || true)"
    [ -n "$list" ] && echo "$list" || printf '%s\n' fxaa cas deband smaa lut dls clarity clarityrcas crystalclear cmaa2
}

# Parameter descriptors of an effect, read from its getParamDescs() source (src/<effect>_params.cpp or
# src/effect_<effect>.cpp), so generated cases follow the code. One TSV line per parameter:
#   key  type  default  min  max  category  combo|options
effect_params() {
    local f
    for f in "src/$1_params.cpp" "src/effect_$1.cpp"; do
        [ -f "$f" ] && grep -q 'getParamDescs() const' "$f" || continue
        awk '
            function flush() { if (key != "") print key "\t" type "\t" def "\t" mn "\t" mx "\t" cat "\t" combo; key = "" }
            function num(s) { sub(/^[^=]*=[ \t]*/, "", s); sub(/[ \t]*,.*$/, "", s); return s }
            /getParamDescs\(\) const/ { inside = 1 }
            !inside { next }
            /\.key[ \t]*=[ \t]*"/ { flush(); key = $0; sub(/.*\.key[ \t]*=[ \t]*"/, "", key); sub(/".*/, "", key)
                                    type = ""; def = ""; mn = ""; mx = ""; cat = ""; combo = ""; incombo = 0 }
            /\.type[ \t]*=/ { type = $0; sub(/.*ParamType::/, "", type); sub(/[^A-Za-z].*/, "", type) }
            /\.defaultVal[ \t]*=/ { def = num($0) }
            /\.minVal[ \t]*=/ { mn = num($0) }
            /\.maxVal[ \t]*=/ { mx = num($0) }
            /\.category[ \t]*=/ { cat = $0; sub(/.*\.category[ \t]*=[ \t]*"/, "", cat); sub(/".*/, "", cat) }
            /\.comboOptions[ \t]*=/ { incombo = 1 }
            incombo { s = $0; sub(/.*\.comboOptions[ \t]*=/, "", s)
                      while (match(s, /"[^"]*"/)) { combo = combo (combo == "" ? "" : "|") substr(s, RSTART + 1, RLENGTH - 2); s = substr(s, RSTART + RLENGTH) }
                      if ($0 ~ /\}/) incombo = 0 }
            END { flush() }
        ' "$f"
        return
    done
}

# Preset names, read from the keys of getPresetTable() in src/<effect>_presets.cpp (top level entries only).
effect_presets() {
    [ -f "src/$1_presets.cpp" ] || return 0
    grep -oE '^[[:space:]]*\{"[A-Za-z0-9_]+",[[:space:]]*$' "src/$1_presets.cpp" | grep -oE '[A-Za-z0-9_]+' || true
}

# Quality level cases of an effect (one per option of its *QualityLevel combo), or a single default case.
matrix_quality() {
    local e="$1" key opts o
    # Readers consume all input instead of exiting early: under pipefail an early exit would SIGPIPE the writer
    # and abort the generator silently.
    IFS=$'\t' read -r key _ _ _ _ _ opts < <(effect_params "$e" | awk -F'\t' '!f && $1 ~ /QualityLevel$/ && $7 != "" {print; f = 1}') || true
    if [ -z "${key:-}" ]; then
        echo "$e:$e"
        return
    fi
    IFS='|' read -ra levels <<< "$opts"
    for o in "${levels[@]}"; do
        echo "${e}_q_$(echo "$o" | tr '[:upper:]' '[:lower:]'):$e:$key=$o"
    done
}

# Full generated matrix of one effect, derived from its descriptors and preset table:
#   quality   every quality level at defaults
#   presets   every preset in the preset table
#   features  every off by default feature switched on at the highest quality level: Bool params that default
#             to 0 (except Debug and *OnlyMode) set to 1, Float params that default to 0 set to a quarter of max
#   enums     every non default value of small Int ranges (e.g. blend modes)
matrix_cases() {
    local e="$1"
    matrix_quality "$e"

    local presetKey p
    presetKey="$(effect_params "$e" | awk -F'\t' '!f && $1 ~ /Preset$/ && $2 == "Combo" {print $1; f = 1}')"
    if [ -n "$presetKey" ]; then
        for p in $(effect_presets "$e"); do echo "${e}_p_$p:$e:$presetKey=$p"; done
    fi

    local features
    features="$(effect_params "$e" | awk -F'\t' '
        $1 ~ /QualityLevel$/ && $7 != "" { split($7, o, "|"); kv[++n] = $1 "=" o[1]; next }
        $2 == "Bool" && $3 + 0 == 0 && $6 != "Debug" && $1 !~ /OnlyMode$/ { kv[++n] = $1 "=1"; next }
        $2 == "Float" && $3 + 0 == 0 && $5 + 0 > 0 { kv[++n] = $1 "=" sprintf("%.3g", $5 * 0.25) }
        END { for (i = 1; i <= n; i++) printf "%s%s", (i > 1 ? "," : ""), kv[i] }')"
    [ -n "$features" ] && echo "${e}_features:$e:$features"

    effect_params "$e" | awk -F'\t' -v e="$e" '
        $2 == "Int" && $4 + 0 >= 0 && $5 - $4 <= 8 {
            # Strip the effect prefix; keys with a different prefix (clarityRBlendMode) lose their lowercase head.
            if (index($1, e) == 1) short = substr($1, length(e) + 1)
            else { match($1, /^[a-z]+/); short = substr($1, RLENGTH + 1) }
            short = tolower(short)
            for (v = $4 + 0; v <= $5 + 0; v++) if (v != $3 + 0) printf "%s_%s_%d:%s:%s=%d\n", e, short, v, e, $1, v
        }'
}

# lut needs a cube file to be useful, so the default matrix skips it.
default_matrix() {
    local e
    for e in $(native_effects); do
        [ "$e" = "lut" ] || matrix_quality "$e"
    done
}

# "a,b+c" -> cases "a:a" and "b_c:b+c"
effects_to_cases() {
    local item
    IFS=',' read -ra items <<< "$1"
    for item in "${items[@]}"; do
        item="$(echo "$item" | tr -d ' ')"
        [ -n "$item" ] && echo "$(echo "$item" | tr '+' '_'):$item"
    done
}

read_cases_file() {
    [ -f "$1" ] || { echo "Cases file not found: $1" >&2; exit 2; }
    sed -e 's/#.*//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' "$1" | grep -v '^$' || true
}

ask() { # ask VAR "prompt" "default"
    local reply
    read -r -p "$2 [$3]: " reply
    printf -v "$1" '%s' "${reply:-$3}"
}

# --- Argument parsing ---
ARGC=$#
while [ $# -gt 0 ]; do
    case "$1" in
        --all) WANT_ALL=1; shift ;;
        --effects) while read -r c; do CASES+=("$c"); done < <(effects_to_cases "$2"); shift 2 ;;
        --matrix)
            IFS=',' read -ra mx <<< "$2"
            for m in "${mx[@]}"; do while read -r c; do CASES+=("$c"); done < <(matrix_cases "$m"); done
            shift 2 ;;
        --cases-file) while read -r c; do CASES+=("$c"); done < <(read_cases_file "$2"); shift 2 ;;
        --set) GLOBAL_KEYS+=("$2"); shift 2 ;;
        --hdr) HDR_MODE="$2"; shift 2 ;;
        --fp16) FP16_MODE="$2"; shift 2 ;;
        --capture) CAPTURE_DIR="$2"; shift 2 ;;
        --capture-frame) CAPTURE_FRAME="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --width) WIDTH="$2"; shift 2 ;;
        --height) HEIGHT="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --out) OUT_CSV="$2"; shift 2 ;;
        --compare) COMPARE_CSV="$2"; shift 2 ;;
        --tolerance) TOLERANCE="$2"; shift 2 ;;
        --ms-tolerance) MS_TOLERANCE="$2"; shift 2 ;;
        --keep-logs) KEEP_LOGS="$2"; shift 2 ;;
        --visible) VISIBLE=1; shift ;;
        --wsi) PERF_WSI="$2"; shift 2 ;;
        --list) LIST_ONLY=1; shift ;;
        -i | --interactive) INTERACTIVE=1; shift ;;
        -h | --help) usage; exit 0 ;;
        -*) echo "Unknown option: $1 (see --help)" >&2; exit 2 ;;
        *) CASES+=("$1"); shift ;;
    esac
done

if [ "$LIST_ONLY" = 1 ]; then
    if [ ${#CASES[@]} -gt 0 ]; then
        printf '%s\n' "${CASES[@]}"
    else
        echo "Native effects:"; native_effects | sed 's/^/  /'
        echo "Default matrix (--all):"; default_matrix | sed 's/^/  /'
        echo "Full matrix of one effect: --list --matrix EFFECT"
    fi
    exit 0
fi

if [ -z "$INTERACTIVE" ] && [ "$ARGC" -eq 0 ] && [ -t 0 ] && [ -t 1 ]; then
    INTERACTIVE=1
fi

# --- Interactive prompts ---
if [ "$INTERACTIVE" = 1 ]; then
    echo "vkBasalt-reloaded performance test (Enter accepts the [default])"
    echo ""
    echo "What do you want to test?"
    echo "  1) default matrix: every native effect + all CrystalClear quality levels (~2.5 min)"
    echo "  2) specific effects or chains"
    echo "  3) full generated matrix of an effect (quality levels, presets, features, enums)"
    echo "  4) custom case strings (name:effect[:key=value,...])"
    echo "  5) cases from a file (one case string per line)"
    ask choice "Choice" "2"
    case "$choice" in
        1) WANT_ALL=1 ;;
        3)
            echo "Native effects: $(native_effects | tr '\n' ' ')"
            ask meffect "Effect" "crystalclear"
            while read -r c; do CASES+=("$c"); done < <(matrix_cases "$meffect") ;;
        4)
            echo "Enter one case per line, empty line to finish:"
            while read -r -p "  case: " c && [ -n "$c" ]; do CASES+=("$c"); done ;;
        5)
            ask cases_file "Cases file" ""
            while read -r c; do CASES+=("$c"); done < <(read_cases_file "$cases_file") ;;
        *)
            echo "Native effects: $(native_effects | tr '\n' ' ')"
            echo "Comma separates cases, '+' chains effects within one case (e.g. cas,smaa+crystalclear)."
            ask effects "Effects" "crystalclear"
            while read -r c; do CASES+=("$c"); done < <(effects_to_cases "$effects") ;;
    esac

    ask keys "Extra config keys for every case, comma separated (e.g. crystalclearQualityLevel=High)" ""
    if [ -n "$keys" ]; then
        IFS=',' read -ra kv <<< "$keys"
        for k in "${kv[@]}"; do [ -n "${k// /}" ] && GLOBAL_KEYS+=("$(echo "$k" | tr -d ' ')"); done
    fi

    ask PERF_WSI "Window system: x11 (Xvfb) or wayland (headless KWin, real HDR with autoHdr=on)" "$PERF_WSI"
    ask HDR_MODE "Effect color path: sdr, pq, hlg or scrgb" "sdr"
    [ "$HDR_MODE" = "sdr" ] && HDR_MODE=""
    ask CAPTURE_DIR "Capture EXR before/after images into DIR instead of timing ('-' = no capture)" "-"
    [ "$CAPTURE_DIR" = "-" ] && CAPTURE_DIR=""
    [ -n "$CAPTURE_DIR" ] && ask CAPTURE_FRAME "Frame to capture" "$CAPTURE_FRAME"

    ask res "Resolution WIDTHxHEIGHT" "${WIDTH}x${HEIGHT}"
    WIDTH="${res%x*}"
    HEIGHT="${res#*x}"
    ask DURATION "Seconds per case" "$DURATION"
    ask BUILD_DIR "Build directory" "$BUILD_DIR"

    default_compare=""
    [ -f "$BUILD_DIR/perf_baseline.csv" ] && default_compare="$BUILD_DIR/perf_baseline.csv"
    ask COMPARE_CSV "Compare against CSV ('-' = no comparison)" "${default_compare:--}"
    [ "$COMPARE_CSV" = "-" ] && COMPARE_CSV=""
    ask OUT_CSV "Save results to CSV (empty = don't save)" ""
    echo ""
fi

case "$HDR_MODE" in
    "" | pq | hlg | scrgb) ;;
    *) echo "--hdr must be pq, hlg or scrgb (got '$HDR_MODE')" >&2; exit 2 ;;
esac
case "$FP16_MODE" in
    "" | on | off) ;;
    *) echo "--fp16 must be on or off (got '$FP16_MODE')" >&2; exit 2 ;;
esac

if [ ${#CASES[@]} -eq 0 ] || [ "$WANT_ALL" = 1 ]; then
    while read -r c; do CASES+=("$c"); done < <(default_matrix)
fi

# Reproducible command line for what is about to run.
cmd="./test_perf.sh"
[ "$BUILD_DIR" != "build" ] && cmd+=" --build-dir $BUILD_DIR"
cmd+=" --width $WIDTH --height $HEIGHT --duration $DURATION"
for k in "${GLOBAL_KEYS[@]}"; do cmd+=" --set $k"; done
[ -n "$HDR_MODE" ] && cmd+=" --hdr $HDR_MODE"
[ -n "$FP16_MODE" ] && cmd+=" --fp16 $FP16_MODE"
[ -n "$CAPTURE_DIR" ] && cmd+=" --capture $CAPTURE_DIR --capture-frame $CAPTURE_FRAME"
[ -n "$OUT_CSV" ] && cmd+=" --out $OUT_CSV"
[ -n "$COMPARE_CSV" ] && cmd+=" --compare $COMPARE_CSV --tolerance $TOLERANCE"
[ -n "$MS_TOLERANCE" ] && cmd+=" --ms-tolerance $MS_TOLERANCE"
[ -n "$KEEP_LOGS" ] && cmd+=" --keep-logs $KEEP_LOGS"
[ "$VISIBLE" = 1 ] && cmd+=" --visible"
[ "$PERF_WSI" != x11 ] && cmd+=" --wsi $PERF_WSI"
for c in "${CASES[@]}"; do cmd+=" '$c'"; done
echo "Command: $cmd"

# --- Preconditions ---
LIB="$(pwd)/$BUILD_DIR/src/libVkLayer_Basalt_reloaded.so"
MANIFEST="$BUILD_DIR/config/VkLayer_Basalt_reloaded.json"
[ -f "$LIB" ] || { echo "Layer not found: $LIB (run: meson compile -C $BUILD_DIR)" >&2; exit 2; }
[ -f "$MANIFEST" ] || { echo "Manifest not found: $MANIFEST" >&2; exit 2; }
command -v vkcube >/dev/null || { echo "vkcube not found (vulkan-tools)" >&2; exit 2; }
[ -n "$COMPARE_CSV" ] && [ ! -f "$COMPARE_CSV" ] && { echo "Compare file not found: $COMPARE_CSV" >&2; exit 2; }
if [ -n "$CAPTURE_DIR" ]; then
    mkdir -p "$CAPTURE_DIR"
    CAPTURE_DIR="$(cd "$CAPTURE_DIR" && pwd)"
fi

WORK="$(mktemp -d)"
# Headless by default (private Xvfb at the requested size); --visible runs on the desktop.
# shellcheck source=tools/headless_display.sh
source tools/headless_display.sh
trap 'headless_display_stop; rm -rf "$WORK"' EXIT
[ "$VISIBLE" = 1 ] && export VKBASALT_TEST_VISIBLE=1
case "$PERF_WSI" in x11 | wayland) ;; *) echo "--wsi must be x11 or wayland" >&2; exit 2 ;; esac
headless_display_start "$PERF_WSI" "${WIDTH}x${HEIGHT}" || exit 2
mkdir -p "$WORK/layer"
# The generated manifest has a relative library_path; implicit layers resolve it via the loader search path,
# which would pick up an installed copy instead of this build.
sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$LIB\"|" "$MANIFEST" > "$WORK/layer/vkbasalt_perf.json"
[ -n "$KEEP_LOGS" ] && mkdir -p "$KEEP_LOGS"

for f in /sys/class/drm/card*/device/power_dpm_force_performance_level; do
    [ -r "$f" ] && echo "GPU power level ($f): $(cat "$f")"
done

# Run one vkcube session. $1 = log path, $2 = effects string, $3 = extra config lines (newline separated),
# $4 = capture directory (optional). With a capture directory, vkcube runs until the layer reports the
# screenshots as saved (they are written on a background thread) or the duration runs out.
run_vkcube() {
    local log="$1" effects="$2" extra="$3" capdir="${4:-}"
    local home="$WORK/home"
    rm -rf "$home"
    mkdir -p "$home/.config/vkBasalt-reloaded"
    {
        echo "effects=$effects"
        echo "enableOnLaunch=true"
        echo "effectTiming=true"
        echo "autoHdr=false"
        echo "fp16AutoTest=off" # its extra passes would disturb the measurement
        echo "scopesEnabled=false"
        echo "hdrCalibrationMode=off"
        if [ -n "$capdir" ]; then
            echo "screenshotFormat=exr"
            echo "screenshotBeforeAfter=true"
            echo "screenshotPath=$capdir"
        fi
        printf '%b' "$extra"
    } > "$home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf"

    local envs=(
        HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache"
        ENABLE_VKBASALT_RELOADED=1 VK_IMPLICIT_LAYER_PATH="$WORK/layer"
        VKBASALT_LOG_LEVEL=debug RADV_DEBUG=shaderstats MESA_SHADER_CACHE_DISABLE=true
    )
    [ -n "$HDR_MODE" ] && envs+=(VKBASALT_TEST_FORCE_COLORSPACE="$HDR_MODE")
    [ "$FP16_MODE" = on ] && envs+=(VKBASALT_FP16=1)
    [ "$FP16_MODE" = off ] && envs+=(VKBASALT_FP16=0)
    [ -n "$capdir" ] && envs+=(VKBASALT_SCREENSHOT_AT_FRAME="$CAPTURE_FRAME")

    if [ -z "$capdir" ]; then
        env "${envs[@]}" timeout --signal=TERM --kill-after=5 "$DURATION" \
            vkcube $VKCUBE_WSI_ARGS --width "$WIDTH" --height "$HEIGHT" --present_mode 0 > "$log" 2>&1 || true
        return
    fi

    # The background writer encodes after.exr then before.exr; each takes seconds at 4K, so allow a separate
    # budget on top of --duration and only stop once both are reported saved. Killing vkcube earlier would
    # leave truncated files behind.
    env "${envs[@]}" timeout --signal=TERM --kill-after=5 $((DURATION + CAPTURE_WRITE_BUDGET)) \
        vkcube $VKCUBE_WSI_ARGS --width "$WIDTH" --height "$HEIGHT" --present_mode 0 > "$log" 2>&1 &
    local pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        [ "$(grep -c 'Screenshot saved' "$log" 2>/dev/null || true)" -ge 2 ] && break
        sleep 0.2
    done
    kill -TERM "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}

# Emit "pipelineHash/shaderHash VALU instr VGPR invThroughput" per RADV stats block, deduplicated.
shader_stats() {
    awk '
        /^\*\*\* SHADER STATS \*\*\*/ { inb = 1; ph = ""; h = ""; valu = 0; ins = 0; vg = 0; thr = 0; next }
        inb && /^Driver pipeline hash:/ { ph = $4 }
        inb && /^Hash:/ { h = $2 }
        inb && /^VGPRs:/ { vg = $2 }
        inb && /^Instructions:/ { ins = $2 }
        inb && /^Inverse Throughput:/ { thr = $3 }
        inb && /^VALU:/ { valu = $2 }
        inb && /^\*+$/ { inb = 0; key = ph "/" h; if (!(key in seen)) { seen[key] = 1; print key, valu, ins, vg, thr } }
    ' "$1"
}

# Median of the GPU ms samples, skipping the first one (pipeline warmup and clock ramp).
median_ms() {
    grep -oE 'Effect timing: GPU [0-9.]+' "$1" | awk '{print $4}' | tail -n +2 | sort -n |
        awk '{v[NR] = $1} END { if (NR == 0) { print "n/a"; exit } m = (NR % 2) ? v[(NR + 1) / 2] : (v[NR / 2] + v[NR / 2 + 1]) / 2; printf "%.3f\n", m }'
}

echo "Baseline run (empty chain) for shader attribution..."
run_vkcube "$WORK/baseline.log" "" ""
shader_stats "$WORK/baseline.log" | awk '{print $1}' > "$WORK/baseline.keys"
HAVE_STATS=1
[ -s "$WORK/baseline.keys" ] || { HAVE_STATS=0; echo "No RADV shader stats found; reporting gpu_ms only."; }

RESULTS="$WORK/results.csv"
echo "case,effect,extent,gpu_ms,valu,instructions,vgprs,inv_throughput,shaders" > "$RESULTS"

for spec in "${CASES[@]}"; do
    IFS=':' read -r name effect keys <<< "$spec"
    [ -n "$name" ] && [ -n "$effect" ] || { echo "Bad case '$spec' (expected name:effect[:k=v,...])" >&2; exit 2; }
    [ -n "$HDR_MODE" ] && name="$name@$HDR_MODE"
    [ "$FP16_MODE" = on ] && name="$name@fp16"
    chain="$(echo "$effect" | tr '+' ':')"

    extra=""
    for k in "${GLOBAL_KEYS[@]}"; do extra+="$k\n"; done
    [ -n "${keys:-}" ] && extra+="$(echo "$keys" | tr ',' '\n')\n"
    if echo ":$chain:" | grep -q ':crystalclear:' && ! printf '%b' "$extra" | grep -q '^crystalclearPreset='; then
        extra+="crystalclearPresetApplied=devfav\n"
    fi

    log="$WORK/$name.log"
    capdir=""
    if [ -n "$CAPTURE_DIR" ]; then
        capdir="$CAPTURE_DIR/$name"
        rm -rf "$capdir"
        mkdir -p "$capdir"
    fi
    printf 'Running %-18s ' "$name"
    run_vkcube "$log" "$chain" "$extra" "$capdir"
    [ -n "$KEEP_LOGS" ] && cp "$log" "$KEEP_LOGS/$name.log"

    missing=""
    IFS=':' read -ra parts <<< "$chain"
    for e in "${parts[@]}"; do
        grep -q "current effectString $e" "$log" && continue
        # The effect before a lut does the lookup itself
        [ "$e" = lut ] && grep -q "(applies the LUT)" "$log" || missing+=" $e"
    done
    if [ -n "$missing" ]; then
        echo "FAILED (effect not created:$missing)"
        [ -n "$KEEP_LOGS" ] || tail -20 "$log"
        exit 1
    fi

    extent="$(grep -oE 'extent=[0-9]+x[0-9]+' "$log" | tail -1 | cut -d= -f2)"
    # The compositor can clamp the window (e.g. display scaling), which makes gpu_ms incomparable.
    if [ -n "$extent" ] && [ "$extent" != "${WIDTH}x${HEIGHT}" ]; then
        echo "(warning: swapchain is $extent, not ${WIDTH}x${HEIGHT}; gpu_ms scales with pixel count) "
    fi

    if [ -n "$capdir" ]; then
        ms="n/a"
        # Only files the layer reported as saved are complete; anything else is a truncated write.
        saved_count="$(grep -c 'Screenshot saved' "$log" || true)"
        if [ "${saved_count:-0}" -lt 2 ]; then
            echo "FAILED (layer reported ${saved_count:-0}/2 screenshots saved at frame $CAPTURE_FRAME; see $capdir/layer.log)"
            cp "$log" "$capdir/layer.log"
            exit 1
        fi
        # Normalize the timestamped file names so capture directories from two builds line up.
        for kind in after before; do
            f="$(ls "$capdir"/*_"$kind"_*.exr 2>/dev/null | head -1 || true)"
            [ -n "$f" ] && mv "$f" "$capdir/$kind.exr"
        done
        cp "$log" "$capdir/layer.log"
    else
        ms="$(median_ms "$log")"
    fi

    if [ "$HAVE_STATS" = 1 ]; then
        read -r valu ins vg thr n < <(shader_stats "$log" | grep -vF -f "$WORK/baseline.keys" |
            awk '{v += $2; i += $3; if ($4 > g) g = $4; t += $5; n++} END {printf "%d %d %d %d %d\n", v, i, g, t, n}')
    else
        valu="" ins="" vg="" thr="" n=""
    fi

    capinfo=""
    [ -n "$capdir" ] && capinfo=" captured: $(cd "$capdir" && ls -- *.exr | tr '\n' ' ')"
    echo "gpu=${ms}ms valu=${valu} instr=${ins} vgpr=${vg} invthr=${thr} (${n} shaders, ${extent})${capinfo}"
    echo "$name,$effect,$extent,$ms,$valu,$ins,$vg,$thr,$n" >> "$RESULTS"
done

echo ""
column -s, -t < "$RESULTS"
if [ -n "$OUT_CSV" ]; then
    mkdir -p "$(dirname "$OUT_CSV")"
    cp "$RESULTS" "$OUT_CSV"
    echo "Saved $OUT_CSV"
fi
[ -n "$CAPTURE_DIR" ] && echo "Captures in $CAPTURE_DIR (compare with: $BUILD_DIR/tools/vkbasalt-image-diff <ref_dir> <test_dir>, needs -Dtools=true)"

# --- Regression check ---
if [ -n "$COMPARE_CSV" ]; then
    echo ""
    echo "Comparing against $COMPARE_CSV (static tolerance ${TOLERANCE}%${MS_TOLERANCE:+, gpu_ms tolerance ${MS_TOLERANCE}%})"
    awk -F, -v tol="$TOLERANCE" -v mstol="$MS_TOLERANCE" '
        function pct(new, old) { return (old > 0) ? (new - old) * 100.0 / old : 0 }
        FNR == 1 { next }
        NR == FNR { ms[$1] = $4; valu[$1] = $5; ins[$1] = $6; vg[$1] = $7; thr[$1] = $8; next }
        !($1 in valu) { printf "  %-18s new case, no reference\n", $1; next }
        {
            bad = ""
            if (valu[$1] != "" && $5 != "") {
                if (pct($5, valu[$1]) > tol) bad = bad " VALU"
                if (pct($6, ins[$1]) > tol) bad = bad " instr"
                if ($7 > vg[$1]) bad = bad " VGPR"
                if (pct($8, thr[$1]) > tol) bad = bad " invthr"
            }
            if (mstol != "" && ms[$1] != "n/a" && $4 != "n/a" && pct($4, ms[$1]) > mstol) bad = bad " gpu_ms"
            printf "  %-18s valu %+6.1f%%  invthr %+6.1f%%  gpu_ms %s -> %s%s\n", $1, pct($5, valu[$1]), pct($8, thr[$1]),
                ms[$1], $4, (bad == "" ? "" : "  REGRESSION:" bad)
            if (bad != "") fail = 1
        }
        END { exit fail }
    ' "$COMPARE_CSV" "$RESULTS" || { echo "❌ Performance regression detected."; exit 1; }
    echo "✅ No performance regression."
fi
