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
             SPEC(65525, highlightClip)},

            {.key        = kWhitePointKey,
             .label      = "SDR White Point (nits)",
             .type       = ParamType::Float,
             .defaultVal = 0.0, // automatic, see resolveWhiteNits
             .minVal     = 80.0,
             .maxVal     = 400.0,
             .step       = 1.0,
             .category   = "Display Calibration",
             .tooltip    = "Brightness of the whole image, 203 = unchanged. Default: 220.\n"
                           "Relative to your desktop: it follows the desktop's brightness.\n"
                           "Midtone Bias Range and Highlight Expansion add to it.",
             SPEC(0, sdrWhitePoint)},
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
        HdrPeak peak)
    {
        Logger::debug("Creating HDR Output Effect");
        vertexCode   = decompressShaderCached(full_screen_triangle_vert);
        fragmentCode = decompressShaderCached(nit_calibration_frag);

        const int32_t applyGainVal = (autoHdrActive || !HdrOutput::calibrationPassthrough(pConfig)) ? 1 : 0;

        // Read config, apply defaults, clamp, write to specData by offset, and build mapEntries
        NitCalibrationSpecData specData = {};
        std::vector<VkSpecializationMapEntry> mapEntries;
        mapEntries.reserve(getParamDescs().size() + 8); // +8 for the constants added below
        const auto& params = getParamDescs();

        loadSpecParams(pConfig, params, &specData, mapEntries, m_paramValues, [](const EffectParamDesc& p) {
            return p.defaultVal;
        });

        if (!autoHdrActive && HdrOutput::calibrationOff(pConfig)) specData.highlightClip = 1;
        specData.hdrPeakNits     = peak.nits;
        specData.displayCodeNits = peak.codeNits;
        mapEntries.push_back(
            {.constantID = 65524, .offset = offsetof(NitCalibrationSpecData, displayCodeNits), .size = sizeof(float)});
        mapEntries.push_back(
            {.constantID = 65527, .offset = offsetof(NitCalibrationSpecData, hdrPeakNits), .size = sizeof(float)});

        // Add non-user-configurable specialization constants
        specData.autoHdrEnabled = autoHdrActive ? 1 : 0;
        mapEntries.push_back(
            {.constantID = 2, .offset = offsetof(NitCalibrationSpecData, autoHdrEnabled), .size = sizeof(int32_t)});

        specData.applyGain = applyGainVal;
        mapEntries.push_back(
            {.constantID = 65526, .offset = offsetof(NitCalibrationSpecData, applyGain), .size = sizeof(int32_t)});

        // Auto HDR samples the fake images through their _SRGB format, so the texture unit does the sRGB decode for free.
        const VkFormat inputViewFormat = HdrOutput::analysisViewFormat(sourceFormat, sourceColorSpace, autoHdrActive);
        const bool hardwareDecoded     = inputViewFormat != sourceFormat || (autoHdrActive && isSRGB(sourceFormat));
        specData.hardwareDecoded       = hardwareDecoded ? 1 : 0;
        mapEntries.push_back(
            {.constantID = 4, .offset = offsetof(NitCalibrationSpecData, hardwareDecoded), .size = sizeof(int32_t)});

        // Both chains with this pass put the pattern in front of it when the tool is on
        specData.debugPattern = g_hdrDebugToolActive.load() ? 1 : 0;
        mapEntries.push_back(
            {.constantID = 6, .offset = offsetof(NitCalibrationSpecData, debugPattern), .size = sizeof(int32_t)});

        specData.sourceColorSpace = static_cast<int32_t>(getColorSpaceMode(sourceFormat, sourceColorSpace));
        mapEntries.push_back(
            {.constantID = 65533,
             .offset     = offsetof(NitCalibrationSpecData, sourceColorSpace),
             .size       = sizeof(int32_t)});

        specData.destColorSpace = static_cast<int32_t>(
            peak.codeNits > 0.0f ? getDisplayEncodedMode(destFormat, destColorSpace)
                                 : getColorSpaceMode(destFormat, destColorSpace));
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

        outputStages.hdr = std::make_shared<HdrOutput>(HdrOutput::Info{
            .pLogicalDevice   = pLogicalDevice,
            .pConfig          = pConfig,
            .sourceFormat     = sourceFormat,
            .sourceColorSpace = sourceColorSpace,
            .destFormat       = destFormat,
            .imageExtent      = imageExtent,
            .inputImages      = inputImages,
            .autoHdrActive    = autoHdrActive,
            .peak             = peak});

        inputViewFormatOverride = inputViewFormat;
        // Init with destFormat so renderpass/framebuffers match the real HDR swapchain
        init(pLogicalDevice, destFormat, imageExtent, inputImages, std::move(outputImages), pConfig);
    }

} // namespace vkBasalt
