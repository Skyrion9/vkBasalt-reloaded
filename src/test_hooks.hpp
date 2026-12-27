#pragma once

#include <cstddef>
#include <cstdint>

#include "vkdispatch.hpp"

namespace vkBasalt
{
    class OverlayManager;
    struct LogicalDevice;
    struct LogicalSwapchain;

    // Test only triggers driven by environment variables, checked once per presented frame (under globalLock) so
    // headless test scripts can reach paths that normally need a key press:
    //   VKBASALT_SCREENSHOT_AT_FRAME=N        screenshot of frame N (pins content and dither seed for image diffs)
    //   VKBASALT_TEST_SHARE_AT_FRAME=N        write the page of Share My Look at frame N
    //   VKBASALT_TEST_FP16_BENCH_AT_FRAME=N   start the Settings tab FP16 test at frame N
    //   VKBASALT_TEST_OPEN_OVERLAY_AT_FRAME=N open the overlay at frame N (Wayland, where no key can be sent)
    //   VKBASALT_TEST_OVERLAY_TAB=N           with this tab, 0 = Shaders, 1 = Auto HDR and so on
    //   VKBASALT_TEST_HDR_DEBUG_EVERY=N       toggle the HDR debug pattern every N frames, like its checkbox
    //   VKBASALT_TEST_SCENE=N                 show test scene N (TestSceneMode) from frame 30 on, like the Auto HDR tab
    //   VKBASALT_TEST_TUNE_HDR=KEY=VALUE      set this option at frame 200, like dragging its slider in the Auto HDR tab
    //   VKBASALT_TEST_COUNT_SUBMITS=1         log the layer's own queue submits every 30 frames (countSubmitsForTest)
    //   VKBASALT_TEST_PICTURE=FILE            replace the game's image before the first effect (recordTestPicture)
    //   VKBASALT_TEST_LOG_WIDGETS=1           log where overlay widgets are, so scripts can click them (logTestWidget)
    // Each variable is read once; unset ones cost one compare per frame.
    void processTestHooks(uint64_t frameNumber, OverlayManager& overlayManager);

    // Test only: with VKBASALT_TEST_COUNT_SUBMITS set, replaces QueueSubmit in the layer's dispatch table with a counting version.
    // The game's submits don't pass through that table. Without the variable the table stays as it is, so it costs nothing.
    void countSubmitsForTest(DeviceDispatch& vkd);

    // Test only: with VKBASALT_TEST_PICTURE set, copies that file over the game's image in front of the effects. It holds raw
    // texels in the game's format and size, made by tools/test_picture.cpp. The game's image is in PRESENT_SRC_KHR before and
    // after. Only called while a chain is recorded, so it costs nothing per frame.
    void recordTestPicture(
        LogicalDevice* pLogicalDevice,
        const LogicalSwapchain* pLogicalSwapchain,
        VkCommandBuffer commandBuffer,
        uint32_t imageIndex);
    // What the layer's images need for it, 0 without the hook
    VkImageUsageFlags testPictureUsage();
    // Before the device is destroyed
    void destroyTestPicture(LogicalDevice* pLogicalDevice);

    // Test only: with VKBASALT_TEST_LOG_WIDGETS set, logs the center of the ImGui item submitted last whenever it moves or shows up again, and
    // whether it is scrolled into view.
    void logTestWidget(const char* name);
    // Test only: with VKBASALT_TEST_LOG_WIDGETS set, logs a text the overlay shows, at most twice a second for each name.
    void logTestText(const char* name, const char* text);
    // Test only: VKBASALT_TEST_CLOSE_SECTION=LABEL closes this section of the Auto HDR tab once, like a click
    bool testClosesSection(const char* label);

    // Test only: factor for the FP16 time of the FP16 test's run number run (from 0), 0 without the hook.
    float testFp16Scale(size_t run);
} // namespace vkBasalt
