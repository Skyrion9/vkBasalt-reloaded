#pragma once

#include <memory>
#include <string>
#include <vector>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    class Config;
    class Effect;
    struct LogicalDevice;
    struct OutputStages;

    // The built in (native) effects by config name. Adding an effect means one entry in effect_registry.cpp; the
    // chain logic in effect_chain.cpp only asks these functions.

    // Creates the built in effect called name, reading firstImages and writing secondImages (the same images when in
    // place). With an HDR stage (only when effectSupportsHdrOutput) it converts to HDR and writes HDR swapchain images,
    // with a Clarity stage (only when effectSupportsClarityOutput) it runs Clarity on its result, with a LUT stage (only when effectSupportsLutOutput) it applies the LUT to its result.
    // Returns nullptr when name is not a built in effect, so the caller can try a ReShade .fx of that name.
    std::shared_ptr<Effect> createBuiltinEffect(
        const std::string& name,
        LogicalDevice* pLogicalDevice,
        VkFormat unormFormat,
        VkFormat srgbFormat,
        VkExtent2D imageExtent,
        const std::vector<VkImage>& firstImages,
        const std::vector<VkImage>& secondImages,
        Config* pConfig,
        VkColorSpaceKHR colorSpace,
        const OutputStages& stages);

    // Whether there is a built in effect with that name
    bool isBuiltinEffect(const std::string& effectName);

    // Whether the effect writes into an image that must carry VK_IMAGE_USAGE_STORAGE_BIT (compute effects such as CMAA2).
    bool effectRequiresStorageBit(const std::string& effectName);

    // Whether the effect can consume and produce the same image buffer, so it needs no second fake slice.
    // Mirrors Effect::supportsInPlace() on the created object.
    bool effectSupportsInPlace(const std::string& effectName);

    // Whether the effect can do the Auto HDR conversion in its own shader when it runs last, saving the separate HDR pass.
    bool effectSupportsHdrOutput(const std::string& effectName);

    // Whether the effect can do the color lookup of a LUT effect right after it in its own shader, saving the LUT's pass.
    bool effectSupportsLutOutput(const std::string& effectName);

    // Whether the effect can run a Clarity effect right after it in its own shader, saving Clarity's pass (approximateMerge).
    bool effectSupportsClarityOutput(const std::string& effectName);
} // namespace vkBasalt
