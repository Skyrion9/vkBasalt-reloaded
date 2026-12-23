#pragma once

#include <cstddef>
#include <cstdint>

#include "vkdispatch.hpp"

namespace vkBasalt
{
    class OverlayManager;

    // Test only triggers driven by environment variables, checked once per presented frame (under globalLock) so
    // headless test scripts can reach paths that normally need a key press:
    //   VKBASALT_SCREENSHOT_AT_FRAME=N        screenshot of frame N (pins content and dither seed for image diffs)
    //   VKBASALT_TEST_FP16_BENCH_AT_FRAME=N   start the Settings tab FP16 test at frame N
    //   VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=N open the overlay at frame N (Wayland, where no key can be sent)
    //   VKBASALT_TEST_HDR_DEBUG_EVERY=N       toggle the HDR debug pattern every N frames, like its checkbox
    //   VKBASALT_TEST_COUNT_SUBMITS=1         log the layer's own queue submits every 30 frames (countSubmitsForTest)
    // Each variable is read once; unset ones cost one compare per frame.
    void processTestHooks(uint64_t frameNumber, OverlayManager& overlayManager);

    // Test only: with VKBASALT_TEST_COUNT_SUBMITS set, replaces QueueSubmit in the layer's dispatch table with a counting version.
    // The game's submits don't pass through that table. Without the variable the table stays as it is, so it costs nothing.
    void countSubmitsForTest(DeviceDispatch& vkd);

    // Test only: factor for the FP16 time of the FP16 test's run number run (from 0), 0 without the hook.
    float testFp16Scale(size_t run);
} // namespace vkBasalt
