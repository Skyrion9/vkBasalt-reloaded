#include "test_hooks.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "buffer.hpp"
#include "config.hpp"
#include "format.hpp"
#include "imgui.h"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "share_page.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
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

        struct TestPicture
        {
            LogicalDevice* pLogicalDevice = nullptr; // the one that owns the buffer
            VkBuffer buffer               = VK_NULL_HANDLE;
            VkDeviceMemory memory         = VK_NULL_HANDLE;
            size_t size                   = 0;
        };
        TestPicture s_picture; // under globalLock like all recording

        const char* testPicturePath()
        {
            static const char* const s_path = std::getenv("VKBASALT_TEST_PICTURE");
            return s_path;
        }

        void loadTestPicture(LogicalDevice* pLogicalDevice, const char* path)
        {
            std::ifstream file(path, std::ios::binary);
            const std::vector<char> texels{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            if (texels.empty()) {
                Logger::err(std::string("Test picture: cannot read ") + path);
                return;
            }
            createBuffer(
                pLogicalDevice, texels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, s_picture.buffer,
                s_picture.memory);
            void* mapped = nullptr;
            if (pLogicalDevice->vkd.MapMemory(pLogicalDevice->device, s_picture.memory, 0, VK_WHOLE_SIZE, 0, &mapped)
                != VK_SUCCESS)
                return;
            std::memcpy(mapped, texels.data(), texels.size());
            pLogicalDevice->vkd.UnmapMemory(pLogicalDevice->device, s_picture.memory);
            s_picture.size = texels.size();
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

        // Test only: VKBASALT_TEST_SHARE_AT_FRAME=N writes the page of Share My Look at frame N, without its button
        static const uint64_t s_shareFrame = []() -> uint64_t {
            const char* v = std::getenv("VKBASALT_TEST_SHARE_AT_FRAME");
            return v ? std::strtoull(v, nullptr, 10) : 0;
        }();
        if (s_shareFrame != 0 && frameNumber == s_shareFrame) requestSharePage("Test", "effects=cas\n");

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
        if (s_openOverlayFrame != 0 && frameNumber == s_openOverlayFrame) {
            overlayManager.toggleAllOverlays();
            if (const char* tab = std::getenv("VKBASALT_TEST_OVERLAY_TAB")) overlayManager.setActiveTab(std::atoi(tab));
            // What the scopes show (ScopeSource)
            if (const char* source = std::getenv("VKBASALT_TEST_SCOPE_SOURCE")) g_scopeSource.store(std::atoi(source));
        }

        // Test only: VKBASALT_TEST_CLOSE_OVERLAY_AT_FRAME=N closes it again
        static const uint64_t s_closeOverlayFrame = []() -> uint64_t {
            const char* v = std::getenv("VKBASALT_TEST_CLOSE_OVERLAY_AT_FRAME");
            return v ? std::strtoull(v, nullptr, 10) : 0;
        }();
        if (s_closeOverlayFrame != 0 && frameNumber == s_closeOverlayFrame) overlayManager.closeAllOverlays();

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

        // Test only: VKBASALT_TEST_SCENE=N shows a scene of the Auto HDR tab
        static const int s_scene = []() -> int {
            const char* v = std::getenv("VKBASALT_TEST_SCENE");
            return v ? std::atoi(v) : 0;
        }();
        if (s_scene != 0 && frameNumber == 30) {
            g_testScene.store(s_scene);
            g_triggerSoftReload = true;
        }

        // Test only: VKBASALT_TEST_TUNE_HDR=KEY=VALUE changes a setting that applies without a rebuild
        static const std::string s_tuning = []() -> std::string {
            const char* v = std::getenv("VKBASALT_TEST_TUNE_HDR");
            return v ? v : "";
        }();
        if (frameNumber == 200 && s_tuning.find('=') != std::string::npos) {
            const size_t split = s_tuning.find('=');
            pConfig->setOption(s_tuning.substr(0, split), s_tuning.substr(split + 1));
            g_hdrTuningRevision.fetch_add(1);
            Logger::debug("Test: tuned " + s_tuning);
        }

        if (s_realQueueSubmit && frameNumber % kSubmitWindow == 0) {
            Logger::debug(
                "Test: " + std::to_string(s_submits.exchange(0)) + " submits in " + std::to_string(kSubmitWindow)
                + " frames");
        }
    }

    void recordTestPicture(
        LogicalDevice* pLogicalDevice,
        const LogicalSwapchain* pLogicalSwapchain,
        VkCommandBuffer commandBuffer,
        uint32_t imageIndex)
    {
        const char* const path = testPicturePath();
        if (!path || !pLogicalSwapchain || imageIndex >= pLogicalSwapchain->fakeImages.size()) return;
        if (!s_picture.pLogicalDevice) {
            s_picture.pLogicalDevice = pLogicalDevice;
            loadTestPicture(pLogicalDevice, path);
        }
        const VkExtent2D extent = pLogicalSwapchain->imageExtent;
        const size_t needed =
            static_cast<size_t>(extent.width) * extent.height * getBytesPerPixel(pLogicalSwapchain->sourceFormat);
        if (s_picture.pLogicalDevice != pLogicalDevice || s_picture.size != needed) {
            if (imageIndex == 0) {
                Logger::warn(
                    "Test picture: has " + std::to_string(s_picture.size) + " bytes, this swapchain needs "
                    + std::to_string(needed));
            }
            return;
        }

        VkImageMemoryBarrier barrier = {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask       = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = pLogicalSwapchain->fakeImages[imageIndex],
            .subresourceRange    = {
                .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel   = 0,
                .levelCount     = 1,
                .baseArrayLayer = 0,
                .layerCount     = 1}};
        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
            nullptr, 1, &barrier);
        const VkBufferImageCopy region = {
            .imageSubresource =
                {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1},
            .imageExtent = {extent.width, extent.height, 1}};
        pLogicalDevice->vkd.CmdCopyBufferToImage(
            commandBuffer, s_picture.buffer, barrier.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
            nullptr, 1, &barrier);
        if (imageIndex == 0) Logger::debug("Test picture: replaces the game's image");
    }

    VkImageUsageFlags testPictureUsage()
    {
        return testPicturePath() ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0;
    }

    void destroyTestPicture(LogicalDevice* pLogicalDevice)
    {
        if (s_picture.pLogicalDevice != pLogicalDevice) return;
        if (s_picture.buffer) pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, s_picture.buffer, nullptr);
        if (s_picture.memory) pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, s_picture.memory, nullptr);
        s_picture = {};
    }

    void logTestWidget(const char* name)
    {
        static const bool s_enabled = std::getenv("VKBASALT_TEST_LOG_WIDGETS") != nullptr;
        if (!s_enabled) return;
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        // Clicks need the middle of it, a widget half scrolled in counts as hidden
        const ImVec2 center((low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f);
        const ImVec2 clipLow   = ImGui::GetWindowDrawList()->GetClipRectMin();
        const ImVec2 clipHigh  = ImGui::GetWindowDrawList()->GetClipRectMax();
        const bool visible     = low.y >= clipLow.y && high.y <= clipHigh.y;
        const std::string line = std::string("Test widget: ") + name + " at "
                                 + std::to_string(static_cast<int>(center.x)) + " "
                                 + std::to_string(static_cast<int>(center.y)) + (visible ? " visible" : " hidden");
        struct Logged
        {
            std::string line;
            int frame = -1;
        };
        static std::unordered_map<std::string, Logged> s_logged;
        Logged& last          = s_logged[name];
        const int frame       = ImGui::GetFrameCount();
        const bool reappeared = frame > last.frame + 1; // for example its tab was opened again
        last.frame            = frame;
        if (line == last.line && !reappeared) return;
        last.line = line;
        Logger::debug(line);
    }

    void logTestText(const char* name, const char* text)
    {
        static const bool s_enabled = std::getenv("VKBASALT_TEST_LOG_WIDGETS") != nullptr;
        if (!s_enabled) return;
        static std::unordered_map<std::string, double> s_logged;
        const double now       = ImGui::GetTime();
        const auto [it, isNew] = s_logged.try_emplace(name, now);
        if (!isNew && now - it->second < 0.5) return;
        it->second = now;
        Logger::debug(std::string("Test text: ") + name + ": " + text);
    }

    bool testClosesSection(const char* label)
    {
        static const char* s_label = std::getenv("VKBASALT_TEST_CLOSE_SECTION");
        if (!s_label || std::strcmp(s_label, label) != 0) return false;
        s_label = nullptr;
        return true;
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
