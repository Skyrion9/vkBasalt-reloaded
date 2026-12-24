#!/bin/bash
# test_local.sh [BUILD_DIR] - run the transition tests with a local build (default: build) on your real GPU.
#
# vkcube runs headless (no focus stealing) once on X11 (Xvfb) and once on Wayland (KWin, real HDR).
# VKBASALT_TEST_WSI=x11/wayland picks one, VKBASALT_TEST_VISIBLE=1 runs on the desktop, VKBASALT_TEST_OUT=DIR keeps the logs.
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"
BUILD_DIR="$(realpath "${1:-build}")"
LIB="$BUILD_DIR/src/libVkLayer_Basalt_reloaded.so"
MANIFEST="$BUILD_DIR/config/VkLayer_Basalt_reloaded.json"
for f in "$LIB" "$MANIFEST"; do
    [ -f "$f" ] || { echo "$f not found, build first." >&2; exit 1; }
done

# Implicit layers are only found through VK_IMPLICIT_LAYER_PATH (VK_LAYER_PATH is for explicit ones), which also hides the
# installed system layer. The generated manifest names the library without a path, so point a copy at the build.
LAYER_DIR="$(mktemp -d)"
trap 'rm -rf "$LAYER_DIR"' EXIT
sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$LIB\"|" "$MANIFEST" > "$LAYER_DIR/vkbasalt.json"
export VK_IMPLICIT_LAYER_PATH="$LAYER_DIR"

./test_runtime_transitions.sh

# These two only look at pictures, so they may run at the same time. Both split their cases over several displays.
status=0 formats=""
if [ -x "$BUILD_DIR/tools/vkbasalt-hdr-client" ] && [ "${VKBASALT_TEST_WSI:-auto}" != x11 ]; then
    # Every SDR and HDR swapchain format against calculated levels. Needs the developer tools and KWin.
    ${VKBASALT_TEST_OUT:+env VKBASALT_TEST_OUT="$VKBASALT_TEST_OUT/hdr_formats"} ./test_hdr_formats.sh "$BUILD_DIR" \
        > "$LAYER_DIR/formats.txt" 2>&1 &
    formats=$!
    # It has usually ended by then. Without "true", set -e would end the trap there and report a failure.
    trap 'kill -TERM "$formats" 2> /dev/null || true; wait; rm -rf "$LAYER_DIR"' EXIT
    trap 'exit 130' INT TERM
fi
if [ -x "$BUILD_DIR/tools/vkbasalt-test-picture" ]; then
    # Every effect on black, white, saturated and detailed pictures
    ${VKBASALT_TEST_OUT:+env VKBASALT_TEST_OUT="$VKBASALT_TEST_OUT/pictures"} ./test_pictures.sh "$BUILD_DIR" || status=1
fi
if [ -n "$formats" ]; then
    wait "$formats" || status=1
    cat "$LAYER_DIR/formats.txt"
fi
exit "$status"
