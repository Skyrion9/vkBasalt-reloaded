#include "effect_nit_calibration.hpp"
#include "effect_params.hpp"

#include <math.h>
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <cstring>
#include <cmath>
#include <utility>

#include "shader_sources.hpp"
#include "hdr_detect.hpp"
#include "layer_globals.hpp"

namespace vkBasalt
{
#define SPEC(id, field) \
    .specId = (id), .specOffset = offsetof(NitCalibrationSpecData, field), \
    .specSize = sizeof(((NitCalibrationSpecData*) 0)->field)

    // Static accessor, callable without an instance (used by AutoHDR tab when effect isn't in chain)
    const std::vector<EffectParamDesc>& NitCalibrationEffect::getCalibrationParams()
    {
        static const std::vector<EffectParamDesc> params = {
            {.key          = "hdrToneMapper",
             .label        = "SDR to HDR Conversion",
             .type         = ParamType::Combo,
             .defaultVal   = 0.0,
             .minVal       = 0.0,
             .maxVal       = 1.0,
             .step         = 1.0,
             .comboOptions = {"quality", "fast"},
             .category     = "Display Calibration",
             .tooltip      = "How SDR games are converted to HDR.\n"
                             "quality: Keeps the game's contrast and colors, only highlights expand (default).\n"
                             "fast: Cheapest, for handhelds and integrated GPUs. Compresses bright tones, less exact.",
             SPEC(65532, toneMapperMode)},

            {.key          = "hdrHighlightRollOff",
             .label        = "Bright Highlights",
             .type         = ParamType::Combo,
             .defaultVal   = 0.0,
             .minVal       = 0.0,
             .maxVal       = 1.0,
             .step         = 1.0,
             .comboOptions = {"rolloff", "clip"},
             .category     = "Display Calibration",
             .tooltip = "What happens to parts of an HDR game that are brighter than your display.\n"
                        "rolloff: Compresses only the highlights (BT.2390), so clouds and explosions keep detail.\n"
                        "It learns the game's brightest level while you play (default).\n"
                        "clip: Cuts them off at your display's peak.",
             SPEC(5, highlightClip)},

            {.key        = "sdrWhitePointNits",
             .label      = "SDR White Point (nits)",
             .type       = ParamType::Float,
             .defaultVal = kDefaultSdrWhiteNits,
             .minVal     = 80.0,
             .maxVal     = 400.0,
             .step       = 1.0,
             .category   = "Display Calibration",
             .tooltip    = "Reference white luminance for SDR content.\n"
                           "100 = ITU-R BT.709 reference\n"
                           "203 = HDR10 standard SDR white\n"
                           "220 = default\n"
                           "80-120 = dim room viewing",
             SPEC(0, sdrWhitePoint)},

            {.key        = "hdrPeakNits",
             .label      = "Peak Brightness (nits)",
             .type       = ParamType::Float,
             .defaultVal = 1000.0,
             .minVal     = 200.0,
             .maxVal     = 10000.0,
             .step       = 10.0,
             .category   = "Display Calibration",
             .tooltip    = "Maximum display luminance.\n"
                           "Clamps HDR highlights to your display's measured peak.\n"
                           "Common values: 400 (entry HDR), 600-1000 (mid-range), 2000+ (high-end OLED/MiniLED).",
             SPEC(1, hdrPeakNits)},
        };
        return params;
    }

    NitCalibrationEffect::NitCalibrationEffect(
        LogicalDevice* pLogicalDevice,
        VkFormat sourceFormat,
        VkFormat destFormat,
        VkExtent2D imageExtent,
        std::vector<VkImage> inputImages,
        std::vector<VkImage> outputImages,
        Config* pConfig,
        VkColorSpaceKHR sourceColorSpace,
        VkColorSpaceKHR destColorSpace,
        bool autoHdrActive,
        const std::string& monitorName)
    {
        Logger::debug("Creating HDR Output Effect");
        vertexCode   = decompressShaderCached(full_screen_triangle_vert);
        fragmentCode = decompressShaderCached(nit_calibration_frag);

        // Determine calibration mode for native HDR passthrough
        auto calibMode = pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
        bool isPassthrough =
            (calibMode == "passthrough") || (calibMode == "manual" && g_manualCalibrationPaused.load());
        int32_t applyGainVal      = (autoHdrActive || !isPassthrough) ? 1 : 0;

        // Read config, apply defaults, clamp, write to specData by offset, and build mapEntries
        NitCalibrationSpecData specData = {};
        std::vector<VkSpecializationMapEntry> mapEntries;
        mapEntries.reserve(getParamDescs().size() + 5); // +5 for the constants added below
        const auto& params = getParamDescs();

        // Fetch system-detected display values to use as intelligent fallbacks
        DisplayHdrInfo detected = detectDisplayHdrCalibration(pConfig, monitorName);

        loadSpecParams(pConfig, params, &specData, mapEntries, m_paramValues, [&](const EffectParamDesc& p) {
            // System detected display values replace the hardcoded defaults when available and not 0.
            if (p.key == "sdrWhitePointNits" && detected.detected && detected.sdrWhitePointNits > 0.0f)
                return static_cast<double>(detected.sdrWhitePointNits);
            if (p.key == "hdrPeakNits" && detected.detected && detected.peakBrightnessNits > 0.0f)
                return static_cast<double>(detected.peakBrightnessNits);
            return p.defaultVal;
        });

        // Add non-user-configurable specialization constants
        specData.autoHdrEnabled = autoHdrActive ? 1 : 0;
        mapEntries.push_back(
            {.constantID = 2, .offset = offsetof(NitCalibrationSpecData, autoHdrEnabled), .size = sizeof(int32_t)});

        specData.applyGain = applyGainVal;
        mapEntries.push_back(
            {.constantID = 3, .offset = offsetof(NitCalibrationSpecData, applyGain), .size = sizeof(int32_t)});

        // Auto HDR samples the fake images through their _SRGB format, so the texture unit does the sRGB decode for free.
        const VkFormat inputViewFormat = HdrOutput::analysisViewFormat(sourceFormat, sourceColorSpace, autoHdrActive);
        const bool hardwareDecoded     = inputViewFormat != sourceFormat || (autoHdrActive && isSRGB(sourceFormat));
        specData.hardwareDecoded       = hardwareDecoded ? 1 : 0;
        mapEntries.push_back(
            {.constantID = 4, .offset = offsetof(NitCalibrationSpecData, hardwareDecoded), .size = sizeof(int32_t)});

        specData.sourceColorSpace = static_cast<int32_t>(getColorSpaceMode(sourceFormat, sourceColorSpace));
        mapEntries.push_back(
            {.constantID = 65533,
             .offset     = offsetof(NitCalibrationSpecData, sourceColorSpace),
             .size       = sizeof(int32_t)});

        specData.destColorSpace = static_cast<int32_t>(getColorSpaceMode(destFormat, destColorSpace));
        mapEntries.push_back(
            {.constantID = 65534, .offset = offsetof(NitCalibrationSpecData, destColorSpace), .size = sizeof(int32_t)});

        m_specData       = specData;
        m_specMapEntries = mapEntries;

        m_specInfo.mapEntryCount = static_cast<uint32_t>(m_specMapEntries.size());
        m_specInfo.pMapEntries   = m_specMapEntries.data();
        m_specInfo.dataSize      = sizeof(NitCalibrationSpecData);
        m_specInfo.pData         = &m_specData;

        pVertexSpecInfo   = nullptr;
        pFragmentSpecInfo = &m_specInfo;

        hdrOutput = std::make_shared<HdrOutput>(HdrOutput::Info{
            .pLogicalDevice   = pLogicalDevice,
            .pConfig          = pConfig,
            .sourceFormat     = sourceFormat,
            .sourceColorSpace = sourceColorSpace,
            .destFormat       = destFormat,
            .imageExtent      = imageExtent,
            .inputImages      = inputImages,
            .autoHdrActive    = autoHdrActive,
            .passthrough      = isPassthrough,
            .monitorName      = monitorName});

        // Init with destFormat so renderpass/framebuffers match the real HDR swapchain
        init(pLogicalDevice, destFormat, imageExtent, inputImages, std::move(outputImages), pConfig);

        // Recreate input views in the source's format as fake images are SDR
        if (inputViewFormat != destFormat) {
            for (size_t i = 0; i < inputImages.size(); i++) {
                pLogicalDevice->vkd.DestroyImageView(pLogicalDevice->device, inputImageViews[i], nullptr);
                // Restrict usage to SAMPLED_BIT to satisfy VUID-VkImageViewCreateInfo-usage-02275.
                // The fake images have STORAGE_BIT, but SRGB views don't support storage.
                VkImageViewUsageCreateInfo usageRestriction = {};
                usageRestriction.sType                      = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
                usageRestriction.usage                      = VK_IMAGE_USAGE_SAMPLED_BIT;

                VkImageViewCreateInfo viewInfo = {};
                viewInfo.sType                 = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                viewInfo.pNext                 = &usageRestriction;
                viewInfo.image                 = inputImages[i];
                viewInfo.viewType              = VK_IMAGE_VIEW_TYPE_2D;
                viewInfo.format                = inputViewFormat;
                viewInfo.subresourceRange      = {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1};
                pLogicalDevice->vkd.CreateImageView(pLogicalDevice->device, &viewInfo, nullptr, &inputImageViews[i]);

                VkDescriptorImageInfo imgInfo = {};
                imgInfo.sampler               = sampler;
                imgInfo.imageView             = inputImageViews[i];
                imgInfo.imageLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                VkWriteDescriptorSet write    = {};
                write.sType                   = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                write.dstSet                  = imageDescriptorSets[i];
                write.dstBinding              = 0;
                write.descriptorCount         = 1;
                write.descriptorType          = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo              = &imgInfo;
                pLogicalDevice->vkd.UpdateDescriptorSets(pLogicalDevice->device, 1, &write, 0, nullptr);
            }
        }
    }

} // namespace vkBasalt
