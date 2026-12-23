#include "test_hooks.hpp"

#include <atomic>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#include "layer_globals.hpp"
#include "logger.hpp"
#include "overlay_manager.hpp"

namespace vkBasalt
{
    namespace
    {
        constexpr uint64_t kSubmitWindow    = 30; // frames
        PFN_vkQueueSubmit s_realQueueSubmit = nullptr;
        std::atomic<uint32_t> s_submits{0};

        VKAPI_ATTR VkResult VKAPI_CALL
        countingQueueSubmit(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits, VkFence fence)
        {
            s_submits.fetch_add(1, std::memory_order_relaxed);
            return s_realQueueSubmit(queue, submitCount, pSubmits, fence);
        }
    } // namespace

    void countSubmitsForTest(DeviceDispatch& vkd)
    {
        // Only the first device is counted, the tests don't create more.
        if (s_realQueueSubmit || !std::getenv("VKBASALT_TEST_COUNT_SUBMITS")) return;
        s_realQueueSubmit = vkd.QueueSubmit;
        vkd.QueueSubmit   = countingQueueSubmit;
    }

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

        // Test only: VKBASALT_TEST_HDR_DEBUG_EVERY=N turns the HDR debug pattern on at frame N, off at 2N and so on, like the
        // checkbox in the Auto HDR tab, which can't be reached on headless Wayland.
        static const uint64_t s_hdrDebugFrames = []() -> uint64_t {
            const char* v = std::getenv("VKBASALT_TEST_HDR_DEBUG_EVERY");
            return v ? std::strtoull(v, nullptr, 10) : 0;
        }();
        if (s_hdrDebugFrames != 0 && frameNumber % s_hdrDebugFrames == 0) {
            g_hdrDebugToolActive.store(!g_hdrDebugToolActive.load());
            g_triggerSoftReload = true;
        }

        if (s_realQueueSubmit && frameNumber % kSubmitWindow == 0) {
            Logger::debug(
                "Test: " + std::to_string(s_submits.exchange(0)) + " submits in " + std::to_string(kSubmitWindow)
                + " frames");
        }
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
