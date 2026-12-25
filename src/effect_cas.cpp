#include "effect_cas.hpp"
#include "effect_params.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>
#include <math.h>
#include <vulkan/vulkan_core.h>

#include "config.hpp"
#include "effect.hpp"
#include "logical_device.hpp"
#include "format.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{

#define SPEC(id, field) \
    .specId = (id), .specOffset = offsetof(CasSpecData, field), .specSize = sizeof(((CasSpecData*) 0)->field)

    CasEffect::CasEffect(
        LogicalDevice* pLogicalDevice,
        VkFormat format,
        VkExtent2D imageExtent,
        std::vector<VkImage> inputImages,
        std::vector<VkImage> outputImages,
        Config* pConfig,
        VkColorSpaceKHR colorSpace,
        OutputStages stages)
    {
        outputStages           = std::move(stages);
        vertexCode             = decompressShaderCached(full_screen_triangle_vert);
        if (outputStages.clarity) {
            fragmentCode = decompressShaderCached(pickClarityShader(ClarityHost::Cas, outputStages));
            m_usesFp16   = outputStages.clarity->usesFp16();
        } else {
            fragmentCode = decompressShaderCached(pickFp16Shader(
                pLogicalDevice, pConfig, "cas",
                pickOutputShader(outputStages, cas_frag, cas_hdr_frag, cas_lut_frag, cas_lut_hdr_frag),
                pickOutputShader(
                    outputStages, cas_fp16_frag, cas_fp16_hdr_frag, cas_fp16_lut_frag, cas_fp16_lut_hdr_frag),
                &m_usesFp16));
        }
        this->pushConstantSize = 0;

        ColorSpaceMode csm = getColorSpaceMode(format, colorSpace);

        const auto& params   = getParamDescs();
        CasSpecData specData = {};
        std::vector<VkSpecializationMapEntry> mapEntries;
        mapEntries.reserve(params.size() + 1);

        loadSpecParams(pConfig, params, &specData, mapEntries, m_paramValues);

        specData.colorSpaceMode = static_cast<int32_t>(csm);
        mapEntries.push_back(
            {.constantID = 65535, .offset = offsetof(CasSpecData, colorSpaceMode), .size = sizeof(int32_t)});

        VkSpecializationInfo specializationInfo;
        specializationInfo.mapEntryCount = static_cast<uint32_t>(mapEntries.size());
        specializationInfo.pMapEntries   = mapEntries.data();
        specializationInfo.dataSize      = sizeof(CasSpecData);
        specializationInfo.pData         = &specData;

        pVertexSpecInfo   = nullptr;
        pFragmentSpecInfo = &specializationInfo;

        init(pLogicalDevice, format, imageExtent, std::move(inputImages), std::move(outputImages), pConfig);
    }

    CasEffect::~CasEffect() = default;

    const std::vector<EffectParamDesc>& CasEffect::getParamDescs() const
    {
        static const std::vector<EffectParamDesc> params = {
            {.key        = "casSharpness",
             .label      = "Sharpness",
             .type       = ParamType::Float,
             .defaultVal = 0.4,
             .minVal     = 0.0,
             .maxVal     = 1.0,
             .step       = 0.01,
             .category   = "Sharpening",
             SPEC(0, sharpness)},

            {.key        = "casContrastLimit",
             .label      = "Contrast Limit",
             .type       = ParamType::Float,
             .defaultVal = 0.0,
             .minVal     = 0.0,
             .maxVal     = 1.0,
             .step       = 0.01,
             .category   = "Sharpening",
             SPEC(1, contrastLimit)},
        };
        return params;
    }
} // namespace vkBasalt
