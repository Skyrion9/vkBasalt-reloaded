#pragma once

#include "vulkan_include.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace vkBasalt
{
    struct LogicalDevice;
    struct LogicalSwapchain;
    class Config;
    class OverlayManager;
    class Effect;

    // Build the full effect chain for a swapchain. Called from vkBasalt_GetSwapchainImagesKHR on initial creation, swapchain != VK_NULL_HANDLE triggers overlay initialization.
    void buildEffectChain(
        LogicalDevice* pDevice,
        LogicalSwapchain* pSwapchain,
        VkSwapchainKHR swapchain,
        Config* pConfig,
        OverlayManager& overlayManager);

    // Destroy and rebuild all effects for a swapchain. Called from hotkey/reload handlers.
    void rebuildEffectChain(
        LogicalDevice* pDevice,
        LogicalSwapchain* pSwapchain,
        Config* pConfig,
        OverlayManager& overlayManager,
        bool waitForIdle = true);

    // The live effect called name, also when another effect does its work (a merged lut). Null when it is not in the chain.
    Effect* findEffect(const LogicalSwapchain& swapchain, const std::string& name);

    // Check if HDR output effect (Auto HDR or Calibration) is needed for the given swapchain.
    bool isHdrOutputNeeded(Config* pConfig, LogicalSwapchain* pLogicalSwapchain);

    // True when the AutoHDR tab has drawn with scopes enabled within the last few frames.
    // Lets passthrough reclaim the fake pool while the checkbox is on but not viewed.
    bool scopesActivelyViewed();

    // Whether the last normal effect may render straight into the real swapchain images, skipping the final transfer.
    // Graphics effects need only COLOR_ATTACHMENT_BIT (all swapchain formats support it).
    // Compute effects additionally require the real image to support storage.
    bool canWriteDirectToRealSwapchain(
        LogicalDevice* pLogicalDevice, VkFormat realSwapchainFormat, const std::string& effectName);

    // How many fake image slices the chain requires. effectsBypassed treats the configured chain as inert (the active chain is just a slice 0 transfer).
    uint32_t getRequiredFakeSlices(
        LogicalDevice* pLogicalDevice,
        Config* pConfig,
        const LogicalSwapchain* pLogicalSwapchain,
        const std::vector<std::string>& effectStrings,
        bool hdrOutputNeeded,
        bool effectsBypassed);

    // Whether something in the chain writes the fake images from a compute shader. Storage usage can cost color compression, so
    // the pool only gets it on demand. A change needs a swapchain rebuild, since the game holds the images.
    bool chainNeedsStorageImages(const std::vector<std::string>& effectStrings);

    // True when the display's peak differs visibly from the one the chain was built with, so it needs a rebuild.
    bool hdrPeakOutdated(Config* pConfig, LogicalSwapchain* pLogicalSwapchain);

    // True when the chain still runs the separate HDR pass although its last effect could convert to HDR itself, which is the
    // case after the scopes were closed. A rebuild then switches over.
    // Whether the HDR output should be encoded for the display, see LogicalSwapchain::displayEncoded. hdrDisplayFormat=false
    // turns it off.
    bool wantsDisplayEncoding(Config* pConfig, LogicalSwapchain* pLogicalSwapchain);
    bool hdrMergePending(Config* pConfig, const LogicalSwapchain* pLogicalSwapchain);

    // Free command buffers, clear effects, and build the default no-effect fallback chain.
    void rebuildFallbackChain(LogicalDevice* pLogicalDevice, LogicalSwapchain* pLogicalSwapchain, Config* pConfig);

    // Remove empty strings that the config parser produces for an empty "effects =" option (parses as [""]).
    // Unfiltered effect lists missize the fake image pool as an empty name may appear like a valid, real effect.
    void pruneEmptyEffectNames(std::vector<std::string>& effectStrings);
} // namespace vkBasalt
