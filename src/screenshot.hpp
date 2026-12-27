#pragma once

#include "auto_hdr_curve.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "share_page.hpp"

#include <optional>
#include <string>

namespace vkBasalt
{
    // Records a copy of the game's image for the picture without effects. The effects may write into that image (CMAA2 does) and
    // its contents are dropped after them, so this has to be submitted ahead of them, in the same frame as captureScreenshot,
    // which then saves both pictures. Returns null when there is nothing to copy.
    VkCommandBuffer copyBeforeEffects(LogicalDevice* pDevice, const LogicalSwapchain* pSwapchain, uint32_t imageIndex);
    // Frees a copy that no screenshot took over, does nothing without one.
    void dropBeforeCopy();

    // Submits a GPU copy of the current frame. Non-blocking as the actual file
    // write happens on the next frame via processPendingScreenshot().
    // format: "png", "jpg", "bmp", "tga", "hdr", "exr"
    // quality: JPEG quality 1-100 (ignored for other formats)
    // The copy waits on waitSemaphore and signals signalSemaphore, which the present has to wait on instead: the copy changes
    // the image's layout, so it must be done before the image is shown. Returns false when nothing was submitted.
    // With a receiver the picture goes there as JPEG instead of into a file, for an HDR image as HDR and as SDR. autoHdr: what
    // Auto HDR did to this image, so that the SDR one is the picture with Auto HDR off.
    bool captureScreenshot(
        LogicalDevice* pDevice,
        LogicalSwapchain* pSwapchain,
        uint32_t imageIndex,
        VkSemaphore waitSemaphore,
        VkSemaphore signalSemaphore,
        const std::string& outputPath,
        const std::string& format,
        int quality,
        float sdrWhitePointNits                    = 203.0f,
        const PictureReceiver& receiver            = {},
        const std::optional<AutoHdrCurve>& autoHdr = {});

    // Returns true if a screenshot GPU copy is in flight.
    bool hasPendingScreenshot();

    // Call only when hasPendingScreenshot() returns true. Polls the GPU fence, reads back pixels when done, and writes the file.
    bool processPendingScreenshot();
    // Saves a screenshot that this device still works on, before the device goes, and waits until the files are written: the
    // layer is unloaded with the instance, a writer must not outlive it.
    void finishScreenshots(LogicalDevice* pDevice);

} // namespace vkBasalt
