#!/bin/bash
# test_perf.sh - Per effect performance benchmark for vkBasalt-reloaded.
#
# Runs vkcube once per test case with only that case's effect chain and reports:
#   gpu_ms   median GPU time of the effect chain from the layer's own timestamp queries (effectTiming)
#   static   RADV compiler statistics for the shaders the case added over an empty chain baseline:
#            VALU, total instructions, max VGPRs and inverse throughput (summed over all passes).
#
# Static stats are deterministic for a given driver, so they are the regression gate. GPU ms depends on
# clocks and system load; treat it as informational unless --ms-tolerance is given.
# The user's config is never touched: every run uses a throwaway HOME.
#
# Two ways to run:
#   ./test_perf.sh                 interactive: asks what to test (when run from a terminal without arguments)
#   ./test_perf.sh [options] ...   scripted: everything comes from flags, nothing is asked
#
# Selecting what to test (combinable):
#   --all                 the default matrix: every native effect at defaults + all CrystalClear quality levels
#   --effects LIST        comma separated effects, one case each; chain several with '+'
#                         e.g. --effects cas,smaa+crystalclear
#   case ...              full case strings  name:effect[:key=value,key=value...]
#                         e.g. cc_ultra:crystalclear:crystalclearQualityLevel=Ultra
#                              aa_chain:smaa+crystalclear
#   Without any selection in scripted mode, --all is used.
#
# Options:
#   --set KEY=VALUE       extra config key for every case (repeatable), e.g. --set crystalclearContrast=0
#   --build-dir DIR       build directory with src/ and config/ (default: build)
#   --width N --height N  requested swapchain size (default: 3840x2160)
#   --duration S          seconds per case (default: 10)
#   --out FILE            write results as CSV
#   --compare FILE        compare against a previous CSV; exits 1 when a static metric regresses
#   --tolerance PCT       allowed static metric increase in percent (default: 0)
#   --ms-tolerance PCT    also fail when gpu_ms regresses by more than PCT percent (off by default)
#   --keep-logs DIR       keep per case logs in DIR
#   --list                print the native effects and the default matrix, then exit
#   -i, --interactive     force the interactive prompts
#   -h, --help            show this help
#
# Examples:
#   ./test_perf.sh --effects crystalclear --set crystalclearQualityLevel=High --out build/perf_baseline.csv
#   ./test_perf.sh --effects crystalclear --set crystalclearQualityLevel=High --compare build/perf_baseline.csv
#   ./test_perf.sh --all --width 3072 --height 1728 --out build/perf_baseline.csv
#
# Notes:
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
INTERACTIVE=""
WANT_ALL=0
CASES=()
GLOBAL_KEYS=()

usage() { sed -n '2,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; }

# Native effect names straight from the factory table, so the list never drifts from the code.
native_effects() {
    local list
    list="$(sed -n '/builtinEffects = {/,/^    };/p' src/effect_chain.cpp 2>/dev/null | grep -oE '^\s*\{"[a-z0-9]+",' | grep -oE '[a-z0-9]+' || true)"
    [ -n "$list" ] && echo "$list" || printf '%s\n' fxaa cas deband smaa lut dls clarity clarityrcas crystalclear cmaa2
}

# lut needs a cube file to be useful, so the default matrix skips it.
default_matrix() {
    local e
    for e in $(native_effects); do
        case "$e" in
            lut | crystalclear) ;;
            *) echo "$e:$e" ;;
        esac
    done
    local q
    for q in Perfect Ultra High Medium iGPU; do
        echo "cc_$(echo "$q" | tr '[:upper:]' '[:lower:]'):crystalclear:crystalclearQualityLevel=$q"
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
        --set) GLOBAL_KEYS+=("$2"); shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --width) WIDTH="$2"; shift 2 ;;
        --height) HEIGHT="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --out) OUT_CSV="$2"; shift 2 ;;
        --compare) COMPARE_CSV="$2"; shift 2 ;;
        --tolerance) TOLERANCE="$2"; shift 2 ;;
        --ms-tolerance) MS_TOLERANCE="$2"; shift 2 ;;
        --keep-logs) KEEP_LOGS="$2"; shift 2 ;;
        --list)
            echo "Native effects:"; native_effects | sed 's/^/  /'
            echo "Default matrix (--all):"; default_matrix | sed 's/^/  /'
            exit 0 ;;
        -i | --interactive) INTERACTIVE=1; shift ;;
        -h | --help) usage; exit 0 ;;
        -*) echo "Unknown option: $1 (see --help)" >&2; exit 2 ;;
        *) CASES+=("$1"); shift ;;
    esac
done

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
    echo "  3) CrystalClear quality levels only"
    echo "  4) custom case strings (name:effect[:key=value,...])"
    ask choice "Choice" "2"
    case "$choice" in
        1) WANT_ALL=1 ;;
        3) while read -r c; do CASES+=("$c"); done < <(default_matrix | grep '^cc_') ;;
        4)
            echo "Enter one case per line, empty line to finish:"
            while read -r -p "  case: " c && [ -n "$c" ]; do CASES+=("$c"); done ;;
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

if [ ${#CASES[@]} -eq 0 ] || [ "$WANT_ALL" = 1 ]; then
    while read -r c; do CASES+=("$c"); done < <(default_matrix)
fi

# Reproducible command line for what is about to run.
cmd="./test_perf.sh"
[ "$BUILD_DIR" != "build" ] && cmd+=" --build-dir $BUILD_DIR"
cmd+=" --width $WIDTH --height $HEIGHT --duration $DURATION"
for k in "${GLOBAL_KEYS[@]}"; do cmd+=" --set $k"; done
[ -n "$OUT_CSV" ] && cmd+=" --out $OUT_CSV"
[ -n "$COMPARE_CSV" ] && cmd+=" --compare $COMPARE_CSV --tolerance $TOLERANCE"
[ -n "$MS_TOLERANCE" ] && cmd+=" --ms-tolerance $MS_TOLERANCE"
[ -n "$KEEP_LOGS" ] && cmd+=" --keep-logs $KEEP_LOGS"
for c in "${CASES[@]}"; do cmd+=" '$c'"; done
echo "Command: $cmd"

# --- Preconditions ---
LIB="$(pwd)/$BUILD_DIR/src/libVkLayer_Basalt_reloaded.so"
MANIFEST="$BUILD_DIR/config/VkLayer_Basalt_reloaded.json"
[ -f "$LIB" ] || { echo "Layer not found: $LIB (run: meson compile -C $BUILD_DIR)" >&2; exit 2; }
[ -f "$MANIFEST" ] || { echo "Manifest not found: $MANIFEST" >&2; exit 2; }
command -v vkcube >/dev/null || { echo "vkcube not found (vulkan-tools)" >&2; exit 2; }
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY is not set; vkcube needs an X11/XWayland display" >&2; exit 2; }
[ -n "$COMPARE_CSV" ] && [ ! -f "$COMPARE_CSV" ] && { echo "Compare file not found: $COMPARE_CSV" >&2; exit 2; }

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/layer"
# The generated manifest has a relative library_path; implicit layers resolve it via the loader search path,
# which would pick up an installed copy instead of this build.
sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$LIB\"|" "$MANIFEST" > "$WORK/layer/vkbasalt_perf.json"
[ -n "$KEEP_LOGS" ] && mkdir -p "$KEEP_LOGS"

for f in /sys/class/drm/card*/device/power_dpm_force_performance_level; do
    [ -r "$f" ] && echo "GPU power level ($f): $(cat "$f")"
done

# Run one vkcube session. $1 = log path, $2 = effects string, $3 = extra config lines (newline separated)
run_vkcube() {
    local log="$1" effects="$2" extra="$3"
    local home="$WORK/home"
    rm -rf "$home"
    mkdir -p "$home/.config/vkBasalt-reloaded"
    {
        echo "effects=$effects"
        echo "enableOnLaunch=true"
        echo "effectTiming=true"
        echo "autoHdr=false"
        echo "scopesEnabled=false"
        echo "hdrCalibrationMode=off"
        printf '%b' "$extra"
    } > "$home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf"

    env -u WAYLAND_DISPLAY \
        HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache" \
        ENABLE_VKBASALT_RELOADED=1 VK_IMPLICIT_LAYER_PATH="$WORK/layer" \
        VKBASALT_LOG_LEVEL=debug RADV_DEBUG=shaderstats MESA_SHADER_CACHE_DISABLE=true \
        timeout --signal=TERM --kill-after=5 "$DURATION" \
        vkcube --width "$WIDTH" --height "$HEIGHT" --present_mode 0 > "$log" 2>&1 || true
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
    chain="$(echo "$effect" | tr '+' ':')"

    extra=""
    for k in "${GLOBAL_KEYS[@]}"; do extra+="$k\n"; done
    [ -n "${keys:-}" ] && extra+="$(echo "$keys" | tr ',' '\n')\n"
    if echo ":$chain:" | grep -q ':crystalclear:' && ! printf '%b' "$extra" | grep -q '^crystalclearPreset='; then
        extra+="crystalclearPresetApplied=devfav\n"
    fi

    log="$WORK/$name.log"
    printf 'Running %-18s ' "$name"
    run_vkcube "$log" "$chain" "$extra"
    [ -n "$KEEP_LOGS" ] && cp "$log" "$KEEP_LOGS/$name.log"

    missing=""
    IFS=':' read -ra parts <<< "$chain"
    for e in "${parts[@]}"; do
        grep -q "current effectString $e" "$log" || missing+=" $e"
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
    ms="$(median_ms "$log")"

    if [ "$HAVE_STATS" = 1 ]; then
        read -r valu ins vg thr n < <(shader_stats "$log" | grep -vF -f "$WORK/baseline.keys" |
            awk '{v += $2; i += $3; if ($4 > g) g = $4; t += $5; n++} END {printf "%d %d %d %d %d\n", v, i, g, t, n}')
    else
        valu="" ins="" vg="" thr="" n=""
    fi

    echo "gpu=${ms}ms valu=${valu} instr=${ins} vgpr=${vg} invthr=${thr} (${n} shaders, ${extent})"
    echo "$name,$effect,$extent,$ms,$valu,$ins,$vg,$thr,$n" >> "$RESULTS"
done

echo ""
column -s, -t < "$RESULTS"
if [ -n "$OUT_CSV" ]; then
    mkdir -p "$(dirname "$OUT_CSV")"
    cp "$RESULTS" "$OUT_CSV"
    echo "Saved $OUT_CSV"
fi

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
