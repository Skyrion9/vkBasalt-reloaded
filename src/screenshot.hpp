#pragma once

#include "logical_device.hpp"
#include "logical_swapchain.hpp"

#include <string>

namespace vkBasalt
{
    // Submits a GPU copy of the current frame. Non-blocking as the actual file
    // write happens on the next frame via processPendingScreenshot().
    // format: "png", "jpg", "bmp", "tga", "hdr", "exr"
    // quality: JPEG quality 1-100 (ignored for other formats)
    // The copy waits on waitSemaphore and signals signalSemaphore, which the present has to wait on instead: the copy changes
    // the image's layout, so it must be done before the image is shown. Returns false when nothing was submitted.
    bool captureScreenshot(
        LogicalDevice* pDevice,
        LogicalSwapchain* pSwapchain,
        uint32_t imageIndex,
        VkSemaphore waitSemaphore,
        VkSemaphore signalSemaphore,
        bool saveBeforeAfter,
        const std::string& outputPath,
        const std::string& format,
        int quality,
        float sdrWhitePointNits = 203.0f);

    // Returns true if a screenshot GPU copy is in flight.
    bool hasPendingScreenshot();

    // Call only when hasPendingScreenshot() returns true. Polls the GPU fence, reads back pixels when done, and writes the file.
    bool processPendingScreenshot();
    // Waits until the files are written. The layer is unloaded with the instance, a writer must not outlive it.
    void finishScreenshots();

} // namespace vkBasalt
