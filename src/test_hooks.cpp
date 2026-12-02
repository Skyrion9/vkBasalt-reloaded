#include "test_hooks.hpp"

#include <cstdlib>
#include <string>

#include "layer_globals.hpp"
#include "logger.hpp"
#include "overlay_manager.hpp"

namespace vkBasalt
{
    void processTestHooks(uint64_t frameNumber, OverlayManager& overlayManager)
    {
        // Test only: VKBASALT_SCREENSHOT_AT_FRAME=N captures frame N. The frame number pins both the content
        // (vkcube spins per frame) and the dither/grain seed, so two builds can be compared pixel for pixel.
        static const uint64_t s_screenshotFrame = []() -> uint64_t {
            const char* v = std::getenv("VKBASALT_SCREENSHOT_AT_FRAME");
            return v ? std::strtoull(v, nullptr, 10) : 0;
        }();
        if (s_screenshotFrame != 0 && frameNumber == s_screenshotFrame) {
            Logger::info("Test capture: screenshot at frame " + std::to_string(frameNumber));
            g_triggerScreenshot.store(true);
        }

        // Test only: VKBASALT_TEST_FP16_BENCH_AT_FRAME=N starts the Settings tab FP16 test at frame N, so it can
        // run headless under the validation layer.
        static const uint64_t s_fp16BenchFrame = []() -> uint64_t {
            const char* v = std::getenv("VKBASALT_TEST_FP16_BENCH_AT_FRAME");
            return v ? std::strtoull(v, nullptr, 10) : 0;
        }();
        if (s_fp16BenchFrame != 0 && frameNumber == s_fp16BenchFrame) g_triggerFp16Bench.store(true);

        // Test only: VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=N opens the overlay at frame N, like its hotkey, so the
        // overlay input path runs headless where no key can be pressed (Wayland).
        static const uint64_t s_openOverlayFrame = []() -> uint64_t {
            const char* v = std::getenv("VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME");
            return v ? std::strtoull(v, nullptr, 10) : 0;
        }();
        if (s_openOverlayFrame != 0 && frameNumber == s_openOverlayFrame) overlayManager.toggleAllOverlays();
    }
} // namespace vkBasalt
