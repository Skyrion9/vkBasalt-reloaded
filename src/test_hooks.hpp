#pragma once

#include <cstddef>
#include <cstdint>

namespace vkBasalt
{
    class OverlayManager;

    // Test only triggers driven by environment variables, checked once per presented frame (under globalLock) so
    // headless test scripts can reach paths that normally need a key press:
    //   VKBASALT_SCREENSHOT_AT_FRAME=N        screenshot of frame N (pins content and dither seed for image diffs)
    //   VKBASALT_TEST_FP16_BENCH_AT_FRAME=N   start the Settings tab FP16 test at frame N
    //   VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=N open the overlay at frame N (Wayland, where no key can be sent)
    // Each variable is read once; unset ones cost one compare per frame.
    void processTestHooks(uint64_t frameNumber, OverlayManager& overlayManager);

    // Test only: factor for the FP16 time of the FP16 test's run number run (from 0), 0 without the hook.
    float testFp16Scale(size_t run);
} // namespace vkBasalt
