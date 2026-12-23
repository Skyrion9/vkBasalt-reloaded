#include "test_hooks.hpp"

#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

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

    float testFp16Scale(size_t run)
    {
        // Test only: VKBASALT_TEST_FP16_SCALE=3:0.3:0.3 multiplies the measured FP16 time of the first, second and third run,
        // to fake a disturbed measurement or a real change.
        static const std::vector<float> s_scales = []() {
            std::vector<float> scales;
            const char* v = std::getenv("VKBASALT_TEST_FP16_SCALE");
            std::istringstream list(v ? v : "");
            for (std::string s; std::getline(list, s, ':');)
                scales.push_back(std::strtof(s.c_str(), nullptr));
            return scales;
        }();
        return run < s_scales.size() ? s_scales[run] : 0.0f;
    }
} // namespace vkBasalt
