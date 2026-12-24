#include "format.hpp"
#include "logger.hpp"
#include "logical_device.hpp"

#include <vector>
#include <vulkan/vulkan_core.h>

namespace vkBasalt
{
    VkFormat convertToSRGB(VkFormat format)
    {
        switch (format) {
            /*case VK_FORMAT_R8_UNORM:
                return VK_FORMAT_R8_SRGB;
            case VK_FORMAT_R8G8_UNORM:
                return VK_FORMAT_R8G8_SRGB;*/
            case VK_FORMAT_B8G8R8_UNORM: return VK_FORMAT_B8G8R8_SRGB;
            case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
            case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
            case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return VK_FORMAT_A8B8G8R8_SRGB_PACK32;
            case VK_FORMAT_BC1_RGB_UNORM_BLOCK: return VK_FORMAT_BC1_RGB_SRGB_BLOCK;
            case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
            case VK_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_SRGB_BLOCK;
            case VK_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_SRGB_BLOCK;
            case VK_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_BC7_SRGB_BLOCK;
            case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK: return VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK;
            case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK: return VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK;
            case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK: return VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
            case VK_FORMAT_ASTC_4x4_UNORM_BLOCK: return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
            case VK_FORMAT_ASTC_5x4_UNORM_BLOCK: return VK_FORMAT_ASTC_5x4_SRGB_BLOCK;
            case VK_FORMAT_ASTC_5x5_UNORM_BLOCK: return VK_FORMAT_ASTC_5x5_SRGB_BLOCK;
            case VK_FORMAT_ASTC_6x5_UNORM_BLOCK: return VK_FORMAT_ASTC_6x5_SRGB_BLOCK;
            case VK_FORMAT_ASTC_6x6_UNORM_BLOCK: return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
            case VK_FORMAT_ASTC_8x5_UNORM_BLOCK: return VK_FORMAT_ASTC_8x5_SRGB_BLOCK;
            case VK_FORMAT_ASTC_8x6_UNORM_BLOCK: return VK_FORMAT_ASTC_8x6_SRGB_BLOCK;
            case VK_FORMAT_ASTC_8x8_UNORM_BLOCK: return VK_FORMAT_ASTC_8x8_SRGB_BLOCK;
            case VK_FORMAT_ASTC_10x5_UNORM_BLOCK: return VK_FORMAT_ASTC_10x5_SRGB_BLOCK;
            case VK_FORMAT_ASTC_10x6_UNORM_BLOCK: return VK_FORMAT_ASTC_10x6_SRGB_BLOCK;
            case VK_FORMAT_ASTC_10x8_UNORM_BLOCK: return VK_FORMAT_ASTC_10x8_SRGB_BLOCK;
            case VK_FORMAT_ASTC_10x10_UNORM_BLOCK: return VK_FORMAT_ASTC_10x10_SRGB_BLOCK;
            case VK_FORMAT_ASTC_12x10_UNORM_BLOCK: return VK_FORMAT_ASTC_12x10_SRGB_BLOCK;
            case VK_FORMAT_ASTC_12x12_UNORM_BLOCK: return VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
            case VK_FORMAT_PVRTC1_2BPP_UNORM_BLOCK_IMG: return VK_FORMAT_PVRTC1_2BPP_SRGB_BLOCK_IMG;
            case VK_FORMAT_PVRTC1_4BPP_UNORM_BLOCK_IMG: return VK_FORMAT_PVRTC1_4BPP_SRGB_BLOCK_IMG;
            case VK_FORMAT_PVRTC2_2BPP_UNORM_BLOCK_IMG: return VK_FORMAT_PVRTC2_2BPP_SRGB_BLOCK_IMG;
            case VK_FORMAT_PVRTC2_4BPP_UNORM_BLOCK_IMG: return VK_FORMAT_PVRTC2_4BPP_SRGB_BLOCK_IMG;
            default: return format;
        }
    }

    bool supportsStorageImage(LogicalDevice* pLogicalDevice, VkFormat format)
    {
        if (!pLogicalDevice || format == VK_FORMAT_UNDEFINED) return false;

        // SRGB formats don't support VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT in Vulkan. While some drivers may allow, we explicitly reject it to prevent validation/compatibility issues.
        // For SRGB swapchains, the layer will correctly fall back to using TransferEffect to copy from the UNORM fake slice to the SRGB real swapchain images.
        if (isSRGB(format)) {
            return false;
        }

        VkFormatProperties props;
        pLogicalDevice->vki.GetPhysicalDeviceFormatProperties(pLogicalDevice->physicalDevice, format, &props);
        return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
    }

    VkFormat convertToUNORM(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_R8_SRGB: return VK_FORMAT_R8_UNORM;
            case VK_FORMAT_R8G8_SRGB: return VK_FORMAT_R8G8_UNORM;
            case VK_FORMAT_B8G8R8_SRGB: return VK_FORMAT_B8G8R8_UNORM;
            case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
            case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
            case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
            case VK_FORMAT_BC1_RGB_SRGB_BLOCK: return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
            case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
            case VK_FORMAT_BC2_SRGB_BLOCK: return VK_FORMAT_BC2_UNORM_BLOCK;
            case VK_FORMAT_BC3_SRGB_BLOCK: return VK_FORMAT_BC3_UNORM_BLOCK;
            case VK_FORMAT_BC7_SRGB_BLOCK: return VK_FORMAT_BC7_UNORM_BLOCK;
            case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK: return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
            case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK: return VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
            case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
            case VK_FORMAT_ASTC_4x4_SRGB_BLOCK: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
            case VK_FORMAT_ASTC_5x4_SRGB_BLOCK: return VK_FORMAT_ASTC_5x4_UNORM_BLOCK;
            case VK_FORMAT_ASTC_5x5_SRGB_BLOCK: return VK_FORMAT_ASTC_5x5_UNORM_BLOCK;
            case VK_FORMAT_ASTC_6x5_SRGB_BLOCK: return VK_FORMAT_ASTC_6x5_UNORM_BLOCK;
            case VK_FORMAT_ASTC_6x6_SRGB_BLOCK: return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
            case VK_FORMAT_ASTC_8x5_SRGB_BLOCK: return VK_FORMAT_ASTC_8x5_UNORM_BLOCK;
            case VK_FORMAT_ASTC_8x6_SRGB_BLOCK: return VK_FORMAT_ASTC_8x6_UNORM_BLOCK;
            case VK_FORMAT_ASTC_8x8_SRGB_BLOCK: return VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
            case VK_FORMAT_ASTC_10x5_SRGB_BLOCK: return VK_FORMAT_ASTC_10x5_UNORM_BLOCK;
            case VK_FORMAT_ASTC_10x6_SRGB_BLOCK: return VK_FORMAT_ASTC_10x6_UNORM_BLOCK;
            case VK_FORMAT_ASTC_10x8_SRGB_BLOCK: return VK_FORMAT_ASTC_10x8_UNORM_BLOCK;
            case VK_FORMAT_ASTC_10x10_SRGB_BLOCK: return VK_FORMAT_ASTC_10x10_UNORM_BLOCK;
            case VK_FORMAT_ASTC_12x10_SRGB_BLOCK: return VK_FORMAT_ASTC_12x10_UNORM_BLOCK;
            case VK_FORMAT_ASTC_12x12_SRGB_BLOCK: return VK_FORMAT_ASTC_12x12_UNORM_BLOCK;
            case VK_FORMAT_PVRTC1_2BPP_SRGB_BLOCK_IMG: return VK_FORMAT_PVRTC1_2BPP_UNORM_BLOCK_IMG;
            case VK_FORMAT_PVRTC1_4BPP_SRGB_BLOCK_IMG: return VK_FORMAT_PVRTC1_4BPP_UNORM_BLOCK_IMG;
            case VK_FORMAT_PVRTC2_2BPP_SRGB_BLOCK_IMG: return VK_FORMAT_PVRTC2_2BPP_UNORM_BLOCK_IMG;
            case VK_FORMAT_PVRTC2_4BPP_SRGB_BLOCK_IMG: return VK_FORMAT_PVRTC2_4BPP_UNORM_BLOCK_IMG;
            default: return format;
        }
    }

    bool isSRGB(VkFormat format)
    {
        return convertToUNORM(format) != format;
    }

    bool isUNORM(VkFormat format)
    {
        return convertToSRGB(format) != format;
    }

    bool isExtendedRangeFormat(VkFormat format)
    {
        return isFloatFormat(format) || is10BitPackedFormat(format);
    }

    VkFormat getSupportedFormat(
        LogicalDevice* pLogicalDevice,
        const std::vector<VkFormat>& formats,
        VkFormatFeatureFlags features,
        VkImageTiling tiling)
    {
        for (auto& format : formats) {
            VkFormatProperties properties;
            pLogicalDevice->vki.GetPhysicalDeviceFormatProperties(pLogicalDevice->physicalDevice, format, &properties);
            if ((properties.optimalTilingFeatures & features) == features && tiling == VK_IMAGE_TILING_OPTIMAL) {
                return format;
            }
            if ((properties.linearTilingFeatures & features) == features && tiling == VK_IMAGE_TILING_LINEAR) {
                return format;
            }
        }
        Logger::err("No requested format supported");
        return VK_FORMAT_UNDEFINED;
    }

    VkFormat getStencilFormat(LogicalDevice* pLogicalDevice)
    {
        std::vector<VkFormat> stencilFormats = {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
        return getSupportedFormat(pLogicalDevice, stencilFormats, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    }

    bool isDepthFormat(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_D16_UNORM: return true;
            case VK_FORMAT_X8_D24_UNORM_PACK32: return true;
            case VK_FORMAT_D32_SFLOAT: return true;
            case VK_FORMAT_D16_UNORM_S8_UINT: return true;
            case VK_FORMAT_D24_UNORM_S8_UINT: return true;
            case VK_FORMAT_D32_SFLOAT_S8_UINT: return true;
            default: return false;
        }
    }

    bool isStencilFormat(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_S8_UINT: return true;
            case VK_FORMAT_D16_UNORM_S8_UINT: return true;
            case VK_FORMAT_D24_UNORM_S8_UINT: return true;
            case VK_FORMAT_D32_SFLOAT_S8_UINT: return true;
            default: return false;
        }
    }

    uint32_t getBytesPerPixel(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
            case VK_FORMAT_R16G16B16_SFLOAT: return 6;
            case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
            case VK_FORMAT_R32G32B32_SFLOAT: return 12;
            case VK_FORMAT_R64G64B64A64_SFLOAT: return 32;
            case VK_FORMAT_R64G64B64_SFLOAT: return 24;
            default: return 4; // 8-bit RGBA/BGRA and 10-bit packed
        }
    }

    bool isBGRFormat(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_B8G8R8_UNORM:
            case VK_FORMAT_B8G8R8_SRGB:
            case VK_FORMAT_B8G8R8_SNORM:
            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_SRGB:
            case VK_FORMAT_B8G8R8A8_SNORM: return true;
            default: return false;
        }
    }

    bool is10BitPackedFormat(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return true;
            default: return false;
        }
    }

    VkFormat getAlternate10BitFormat(VkFormat format)
    {
        if (format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) return VK_FORMAT_A2R10G10B10_UNORM_PACK32;
        if (format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        return VK_FORMAT_UNDEFINED;
    }

    bool isFloatFormat(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_R16_SFLOAT:
            case VK_FORMAT_R16G16_SFLOAT:
            case VK_FORMAT_R16G16B16_SFLOAT:
            case VK_FORMAT_R16G16B16A16_SFLOAT:
            case VK_FORMAT_R32_SFLOAT:
            case VK_FORMAT_R32G32_SFLOAT:
            case VK_FORMAT_R32G32B32_SFLOAT:
            case VK_FORMAT_R32G32B32A32_SFLOAT:
            case VK_FORMAT_R64_SFLOAT:
            case VK_FORMAT_R64G64_SFLOAT:
            case VK_FORMAT_R64G64B64_SFLOAT:
            case VK_FORMAT_R64G64B64A64_SFLOAT:
            case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
            case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return true;
            default: return false;
        }
    }

    const char* formatName(VkFormat format)
    {
        switch (format) {
            case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8 (8-bit SDR)";
            case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8 sRGB (8-bit SDR)";
            case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8 (8-bit SDR)";
            case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8 sRGB (8-bit SDR)";
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10 (10-bit HDR)";
            case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return "A2R10G10B10 (10-bit HDR)";
            case VK_FORMAT_R16G16B16A16_SFLOAT: return "RGBA16F (scRGB Linear)";
            case VK_FORMAT_R16G16B16_SFLOAT: return "RGB16F (scRGB Linear)";
            case VK_FORMAT_R32G32B32A32_SFLOAT: return "RGBA32F (Linear)";
            case VK_FORMAT_R32G32B32_SFLOAT: return "RGB32F (Linear)";
            default: return "Unknown";
        }
    }

    const char* colorSpaceName(VkColorSpaceKHR colorSpace)
    {
        switch (colorSpace) {
            case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR: return "sRGB";
            case VK_COLOR_SPACE_HDR10_ST2084_EXT: return "HDR10 PQ (ST 2084)";
            case VK_COLOR_SPACE_HDR10_HLG_EXT: return "HDR10 HLG";
            case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return "scRGB Linear";
            case VK_COLOR_SPACE_BT2020_LINEAR_EXT: return "BT.2020 Linear";
            case VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT: return "Display P3 Linear";
            case VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT: return "Display P3 (sRGB Gamma)";
            case VK_COLOR_SPACE_DCI_P3_NONLINEAR_EXT: return "DCI-P3";
            case VK_COLOR_SPACE_BT709_LINEAR_EXT: return "BT.709 Linear";
            case VK_COLOR_SPACE_BT709_NONLINEAR_EXT: return "BT.709";
            case VK_COLOR_SPACE_ADOBERGB_LINEAR_EXT: return "AdobeRGB Linear";
            case VK_COLOR_SPACE_ADOBERGB_NONLINEAR_EXT: return "AdobeRGB";
            case VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT: return "Extended sRGB";
            case VK_COLOR_SPACE_DOLBYVISION_EXT: return "Dolby Vision";
            case VK_COLOR_SPACE_PASS_THROUGH_EXT: return "Pass-Through";
            default: return "Unknown";
        }
    }

    const char* presentModeName(VkPresentModeKHR presentMode)
    {
        switch (presentMode) {
            case VK_PRESENT_MODE_IMMEDIATE_KHR: return "Immediate (No V-Sync)";
            case VK_PRESENT_MODE_MAILBOX_KHR: return "Mailbox (Fast Sync)";
            case VK_PRESENT_MODE_FIFO_KHR: return "FIFO (V-Sync)";
            case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO Relaxed (Adaptive V-Sync)";
            case VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR: return "Shared Demand Refresh";
            case VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR: return "Shared Continuous Refresh";
            default: return "Unknown";
        }
    }

    ColorSpaceMode getColorSpaceMode(VkFormat format, VkColorSpaceKHR colorSpace)
    {
        // 1. Explicit Color Spaces (Check to prevent format-only fallbacks from shadowing wide gamuts)
        if (colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT || colorSpace == VK_COLOR_SPACE_DOLBYVISION_EXT) {
            return ColorSpaceMode::HDR10_PQ;
        }
        if (colorSpace == VK_COLOR_SPACE_HDR10_HLG_EXT) {
            return ColorSpaceMode::HDR_HLG;
        }
        if (colorSpace == VK_COLOR_SPACE_BT2020_LINEAR_EXT) {
            return ColorSpaceMode::HDR_BT2020_LINEAR;
        }
        if (colorSpace == VK_COLOR_SPACE_DISPLAY_P3_LINEAR_EXT) {
            return ColorSpaceMode::HDR_DISPLAY_P3_LINEAR;
        }
        if (colorSpace == VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT
            || colorSpace == VK_COLOR_SPACE_DCI_P3_NONLINEAR_EXT) {
            return ColorSpaceMode::DISPLAY_P3_NONLINEAR;
        }
        if (colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
            return ColorSpaceMode::HDR_SCRGB;
        }

        // The game's side describes the surface itself. Newer Wine Wayland drivers do that for HDR10 and scRGB, so the format
        // tells which one it is.
        if (colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT && is10BitPackedFormat(format)) {
            return ColorSpaceMode::HDR10_PQ;
        }

        // 2. Format-based fallbacks (for games that use FP16 with standard sRGB colorspace but expect HDR behavior)
        if (format == VK_FORMAT_R16G16B16A16_SFLOAT || format == VK_FORMAT_R32G32B32A32_SFLOAT
            || format == VK_FORMAT_R16G16B16_SFLOAT || format == VK_FORMAT_R32G32B32_SFLOAT) {
            return ColorSpaceMode::HDR_SCRGB;
        }

        // Fallback: SDR sRGB
        return ColorSpaceMode::SDR_SRGB;
    }

    ColorSpaceMode getDisplayEncodedMode(VkFormat format, VkColorSpaceKHR colorSpace)
    {
        if (colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT) return ColorSpaceMode::DISPLAY_GAMMA22;
        return getColorSpaceMode(format, colorSpace);
    }

    ColorPrimaries getPrimaries(ColorSpaceMode csm)
    {
        switch (csm) {
            case ColorSpaceMode::HDR10_PQ:
            case ColorSpaceMode::HDR_HLG:
            case ColorSpaceMode::DISPLAY_GAMMA22:
            case ColorSpaceMode::HDR_BT2020_LINEAR: return ColorPrimaries::Rec2020;
            case ColorSpaceMode::HDR_DISPLAY_P3_LINEAR:
            case ColorSpaceMode::DISPLAY_P3_NONLINEAR: return ColorPrimaries::DisplayP3;
            default: return ColorPrimaries::Rec709;
        }
    }

    bool isHDRTransferFunction(ColorSpaceMode csm)
    {
        switch (csm) {
            case ColorSpaceMode::HDR10_PQ:
            case ColorSpaceMode::HDR_HLG:
            case ColorSpaceMode::HDR_SCRGB:
            case ColorSpaceMode::HDR_BT2020_LINEAR:
            case ColorSpaceMode::DISPLAY_GAMMA22:
            case ColorSpaceMode::HDR_DISPLAY_P3_LINEAR: return true;
            default: return false;
        }
    }

} // namespace vkBasalt
