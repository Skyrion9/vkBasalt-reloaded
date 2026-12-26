#!/bin/bash
# run-stress-tests.sh <libVkLayer_Basalt_reloaded.so> [jobs]
# Runs stress_test.cpp against a built layer in a private home folder. Prints one line per run.
# Uses the software GPU (lavapipe) if it is installed, else the default one. VK_ICD_FILENAMES picks another.
#   VALIDATE=1              with the Khronos validation layer and synchronization validation
#   SANITIZER_PRELOAD=...   for a layer built with -Db_sanitize=address, the paths of libasan and libstdc++, separated by ":"
set -uo pipefail
LAYER=$(realpath "${1:?usage: $0 <libVkLayer_Basalt_reloaded.so> [jobs]}") JOBS=${2:-4} # ONLY=<pattern> runs the lines that match
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d); [ -n "${KEEP:-}" ] || trap 'rm -rf "$WORK"' EXIT; [ -z "${KEEP:-}" ] || echo "logs in $WORK"
lavapipe=/usr/share/vulkan/icd.d/lvp_icd.json
[ -n "${VK_ICD_FILENAMES:-}" ] || [ ! -f "$lavapipe" ] || export VK_ICD_FILENAMES=$lavapipe
"${CXX:-c++}" -std=c++20 -O1 -g "$HERE/stress_test.cpp" -o "$WORK/stress" -lvulkan -lpthread || exit 2

run() { # <name> <effects> <scenario>
    local home=$WORK/$1 log=$WORK/$1.log bad
    mkdir -p "$home/.config/vkBasalt-reloaded" "$home/.config/vulkan/implicit_layer.d"
    cat > "$home/.config/vulkan/implicit_layer.d/vkbasalt.json" <<J
{"file_format_version": "1.0.0", "layer": {"name": "VK_LAYER_VKBASALT_RELOADED_post_processing", "type": "INSTANCE",
 "library_path": "$LAYER", "api_version": "1.4.0", "implementation_version": "1", "description": "stress test",
 "functions": {"vkGetInstanceProcAddr": "vkBasalt_GetInstanceProcAddr", "vkGetDeviceProcAddr": "vkBasalt_GetDeviceProcAddr"},
 "enable_environment": {"ENABLE_VKBASALT_RELOADED": "1"}, "disable_environment": {"DISABLE_VKBASALT_RELOADED": "1"}}}
J
    export STRESS_CONFIG=$home/.config/vkBasalt-reloaded/vkBasalt-reloaded.conf
    printf 'effects = %s\nfp16AutoTest = false\n' "$2" > "$STRESS_CONFIG"
    [ "$3" != overlay ] || export VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=2
    [ "$3" != screenshot ] || export VKBASALT_SCREENSHOT_AT_FRAME=3
    [ "$1" != screenshot-folder ] || echo 'screenshotPath = "/proc/no/such/folder"' >> "$STRESS_CONFIG"
    [ "${VALIDATE:-0}" = 1 ] && export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_VALIDATE_SYNC=true \
        VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
    env -u DISPLAY -u WAYLAND_DISPLAY HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/data" \
        XDG_CACHE_HOME="$home/cache" ENABLE_VKBASALT_RELOADED=1 VKBASALT_LOG_LEVEL="${LOG:-info}" VKBASALT_RELOAD_TRIGGER="$home/reload" \
        ASAN_OPTIONS=detect_leaks=0 \
        LD_PRELOAD="${SANITIZER_PRELOAD:-}" timeout 120 "$WORK/stress" "$3" > "$log" 2>&1
    local code=$?
    bad=$(grep -oE 'AddressSanitizer: [A-Za-z-]+|VUID-[A-Za-z0-9_-]+|SYNC-HAZARD[A-Z_-]*|FAILED.*' "$log" | sort -u | tr '\n' ' ')
    grep -q 'config file (global)' "$log" || bad+="the layer was not loaded "
    if [ $code -eq 0 ] && [ -z "$bad" ]; then echo "ok      $1"; else echo "FAILED  $1: exit $code $bad"; fi
}
export -f run; export WORK LAYER

{
    for s in frames features2 multi images devices threads formats; do echo "$s smaa:cas:cmaa2 $s"; done
    for e in cas smaa cmaa2 crystalclear dls; do echo "resize-$e $e resize"; done
    for i in 1 2 3 4; do echo "threads-$i cas threads"; done
    echo "reload cas reload"
    echo "exit smaa:cas exit"
    echo "chain cas chain"; echo "overlay cas overlay"; echo "screenshot cas screenshot"; echo "screenshot-folder cas screenshot"
    [ "${VALIDATE:-0}" = 1 ] || echo "sharing cas sharing"     # needs a second queue family, which a software GPU lacks
    [ "${VALIDATE:-0}" = 1 ] || echo "leak smaa:cas leak"      # the program breaks the rules there on purpose
} | grep -E "${ONLY:-.}" | xargs -P "$JOBS" -L1 bash -c 'run "$@"' _ | sort | tee "$WORK/result"
echo "$(grep -c '^ok' "$WORK/result") ok, $(grep -c '^FAILED' "$WORK/result") failed"
! grep -q '^FAILED' "$WORK/result"
