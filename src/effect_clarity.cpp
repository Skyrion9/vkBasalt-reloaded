#include "effect_clarity.hpp"
#include "effect_params.hpp"

#include <cstdint>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <math.h>
#include <vulkan/vulkan_core.h>

#include "config.hpp"
#include "effect.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "format.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{
#define SPEC(id, field) \
    .specId = (id), .specOffset = offsetof(ClaritySpecData, field), .specSize = sizeof(((ClaritySpecData*) 0)->field)
    ClarityEffect::ClarityEffect(
        LogicalDevice* pLogicalDevice,
        VkFormat format,
        VkExtent2D imageExtent,
        std::vector<VkImage> inputImages,
        std::vector<VkImage> outputImages,
        Config* pConfig,
        VkColorSpaceKHR colorSpace,
        OutputStages stages)
    {
        outputStages = std::move(stages);

        Logger::debug("in creating ClarityEffect");
        vertexCode             = decompressShaderCached(full_screen_triangle_vert);
        fragmentCode           = decompressShaderCached(pickFp16Shader(
            pLogicalDevice, pConfig, "clarity",
            pickOutputShader(outputStages, clarity_frag, clarity_hdr_frag, clarity_lut_frag, clarity_lut_hdr_frag),
            pickOutputShader(
                outputStages, clarity_fp16_frag, clarity_fp16_hdr_frag, clarity_fp16_lut_frag,
                clarity_fp16_lut_hdr_frag),
            &m_usesFp16));
        this->pushConstantSize = 0;

        ColorSpaceMode csm = getColorSpaceMode(format, colorSpace);

        const auto& params       = getParamDescs();
        ClaritySpecData specData = {};
        std::vector<VkSpecializationMapEntry> mapEntries;
        mapEntries.reserve(params.size() + 1);

        loadSpecParams(pConfig, params, &specData, mapEntries, m_paramValues, [&](const EffectParamDesc& p) {
            return paramDefault(pConfig, p);
        });

        mapEntries.push_back({.constantID = 9, .offset = offsetof(ClaritySpecData, step1_x), .size = sizeof(float)});
        mapEntries.push_back({.constantID = 10, .offset = offsetof(ClaritySpecData, step1_y), .size = sizeof(float)});
        mapEntries.push_back({.constantID = 11, .offset = offsetof(ClaritySpecData, step2_x), .size = sizeof(float)});
        mapEntries.push_back({.constantID = 12, .offset = offsetof(ClaritySpecData, step2_y), .size = sizeof(float)});

        specData.colorSpaceMode = static_cast<int32_t>(csm);
        mapEntries.push_back(
            {.constantID = 65535, .offset = offsetof(ClaritySpecData, colorSpaceMode), .size = sizeof(int32_t)});

        float texelSizeX = 1.0f / static_cast<float>(imageExtent.width);
        float texelSizeY = 1.0f / static_cast<float>(imageExtent.height);
        specData.step1_x = specData.pixelOffset * texelSizeX;
        specData.step1_y = specData.pixelOffset * texelSizeY;
        specData.step2_x = specData.step1_x * kFarOffsetScale;
        specData.step2_y = specData.step1_y * kFarOffsetScale;

        VkSpecializationInfo specializationInfo;
        specializationInfo.mapEntryCount = static_cast<uint32_t>(mapEntries.size());
        specializationInfo.pMapEntries   = mapEntries.data();
        specializationInfo.dataSize      = sizeof(ClaritySpecData);
        specializationInfo.pData         = &specData;

        pVertexSpecInfo   = nullptr;
        pFragmentSpecInfo = &specializationInfo;

        init(pLogicalDevice, format, imageExtent, std::move(inputImages), std::move(outputImages), pConfig);
    }

    ClarityEffect::~ClarityEffect()
    {
        // Base class SimpleEffect::~SimpleEffect() handles all the Vulkan resource cleanup.
    }

    double ClarityEffect::paramDefault(Config* pConfig, const EffectParamDesc& p)
    {
        return p.key == "clarityPixelOffset" ? legacyPixelOffset(pConfig, "clarityRadius", "clarityOffset", 2.0f)
                                             : p.defaultVal;
    }

    const std::vector<EffectParamDesc>& ClarityEffect::paramDescs()
    {
        static const std::vector<EffectParamDesc> params = {
            {.key        = "clarityStrength",
             .label      = "Strength",
             .type       = ParamType::Float,
             .defaultVal = 1.0,
             .minVal     = 0.0,
             .maxVal     = 5.0,
             .step       = 0.1,
             .category   = "Sharpening",
             .tooltip    = "Master strength of the bilateral sharpening pass. Controls how strongly the macro-contrast "
                           "delta is applied. Default 1.0.",
             SPEC(2, strength)},

            {.key        = "clarityPixelOffset",
             .label      = "Pixel Offset",
             .type       = ParamType::Float,
             .defaultVal = 4.5,
             .minVal     = kMinPixelOffset,
             .maxVal     = kMaxPixelOffset,
             .step       = 1.0,
             .category   = "Sharpening",
             .tooltip =
                 "Distance in pixels of the near contrast reads. The far reads are always three times as far away. "
                 "Larger = boosts wider features. Default 4.5.",
             .snapToStep = true,
             SPEC(0, pixelOffset)},

            {.key        = "clarityBlendMode",
             .label      = "Blend Mode",
             .type       = ParamType::Int,
             .defaultVal = 1.0,
             .minVal     = 0.0,
             .maxVal     = 6.0,
             .step       = 1.0,
             .category   = "Sharpening",
             .tooltip    = "How the sharpening delta blends with the original.\n"
                           "0: Soft Light\n1: Overlay (default)\n2: Hard Light\n3: Vivid Light (clamped)\n"
                           "4: Linear Light\n5: Additive\n6: Simple offset",
             SPEC(3, blendMode)},

            {.key        = "clarityBlendIfDark",
             .label      = "Blend If Dark",
             .type       = ParamType::Int,
             .defaultVal = 40.0,
             .minVal     = 0.0,
             .maxVal     = 255.0,
             .step       = 1.0,
             .category   = "Sharpening",
             .tooltip = "Pixels darker than this value receive reduced sharpening. 0 = sharpen everything. Default 40.",
             SPEC(4, blendIfDark)},

            {.key        = "clarityBlendIfLight",
             .label      = "Blend If Light",
             .type       = ParamType::Int,
             .defaultVal = 220.0,
             .minVal     = 0.0,
             .maxVal     = 255.0,
             .step       = 1.0,
             .category   = "Sharpening",
             .tooltip =
                 "Pixels brighter than this value receive reduced sharpening. 255 = sharpen everything. Default 220.",
             SPEC(5, blendIfLight)},

            {.key        = "clarityEdgeThreshLow",
             .label      = "Edge Thresh Low",
             .type       = ParamType::Float,
             .defaultVal = 0.05,
             .minVal     = 0.0,
             .maxVal     = 1.0,
             .step       = 0.01,
             .category   = "Protection",
             .tooltip = "Lower edge threshold. Contrast differences below this are fully suppressed. Lower = more fine "
                        "detail passes through. Default 0.05.",
             SPEC(6, edgeThreshLow)},

            {.key        = "clarityEdgeThreshHigh",
             .label      = "Edge Thresh High",
             .type       = ParamType::Float,
             .defaultVal = 0.25,
             .minVal     = 0.0,
             .maxVal     = 1.0,
             .step       = 0.01,
             .category   = "Protection",
             .tooltip    = "Upper edge threshold. Contrast differences above this are fully passed through. The "
                           "Low-to-High range is the smooth transition zone. Default 0.25.",
             SPEC(7, edgeThreshHigh)},

            {.key        = "clarityEnableDithering",
             .label      = "Enable Dithering",
             .type       = ParamType::Bool,
             .defaultVal = 1.0,
             .minVal     = 0.0,
             .maxVal     = 1.0,
             .step       = 1.0,
             .category   = "Dithering",
             .tooltip =
                 "Applies dithering after sharpening to break up banding introduced by the contrast boost. Default on.",
             SPEC(8, enableDithering)},
        };
        return params;
    }
} // namespace vkBasalt
