#ifndef FORMAT_HPP_INCLUDED
#define FORMAT_HPP_INCLUDED

#include <vector>

#include "logical_device.hpp"

namespace vkBasalt
{
    // Returns a matching sRGB format to a UNORM format if it exist, else returns format
    VkFormat convertToSRGB(VkFormat format);
    // Returns a matching UNORM format to a sRGB format if it exist, else returns format
    VkFormat convertToUNORM(VkFormat format);

    uint32_t getBytesPerPixel(VkFormat format);

    VkFormat getSupportedFormat(
        LogicalDevice* pLogicalDevice,
        const std::vector<VkFormat>& formats,
        VkFormatFeatureFlags features,
        VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL);

    VkFormat getStencilFormat(LogicalDevice* pLogicalDevice);

    bool isDepthFormat(VkFormat format);
    bool isStencilFormat(VkFormat format);
    bool isSRGB(VkFormat format);
    bool isUNORM(VkFormat format);
    bool isExtendedRangeFormat(VkFormat format);
    bool isBGRFormat(VkFormat format);
    bool is10BitPackedFormat(VkFormat format);
    VkFormat getAlternate10BitFormat(VkFormat format);
    bool isFloatFormat(VkFormat format);
    bool supportsStorageImage(LogicalDevice* pLogicalDevice, VkFormat format);

    enum class ColorSpaceMode : int32_t {
        SDR_SRGB              = 0, // sRGB transfer function (ALU decode/encode)
        HDR10_PQ              = 1, // ST 2084 (PQ) - Includes HDR10, HDR12, Dolby Vision Profile 8
        HDR_HLG               = 2, // Hybrid Log/Gamma (Broadcast HDR)
        HDR_SCRGB             = 3, // Linear Float (1.0 = 80 nits SDR white)
        HDR_BT2020_LINEAR     = 4, // Linear Float (BT.2020 Primaries, 1.0 = 80 nits SDR white)
        HDR_DISPLAY_P3_LINEAR = 5, // Linear Float (Display P3 Primaries, 1.0 = 80 nits SDR white)
        DISPLAY_P3_NONLINEAR  = 6, // sRGB/Gamma Float (Display P3 Primaries)
        DISPLAY_GAMMA22       = 7  // output encoded for the display (BT.2020 primaries, 2.2 gamma)
    };

    enum class ColorPrimaries { Rec709, Rec2020, DisplayP3 };
    bool isHDRTransferFunction(ColorSpaceMode csm);

    ColorPrimaries getPrimaries(ColorSpaceMode csm);
    ColorSpaceMode getColorSpaceMode(VkFormat format, VkColorSpaceKHR colorSpace);
    // The same for swapchains with LogicalSwapchain::displayEncoded, where VK_COLOR_SPACE_PASS_THROUGH_EXT is DISPLAY_GAMMA22.
    ColorSpaceMode getDisplayEncodedMode(VkFormat format, VkColorSpaceKHR colorSpace);

    // Readable names for Vulkan enums (used by UI tabs)
    const char* formatName(VkFormat format);
    const char* colorSpaceName(VkColorSpaceKHR colorSpace);
    const char* presentModeName(VkPresentModeKHR presentMode);
} // namespace vkBasalt

#endif // FORMAT_HPP_INCLUDED
