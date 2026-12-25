#include "effect_lut.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <vulkan/vulkan_core.h>

#include "config.hpp"
#include "effect_simple.hpp"
#include "format.hpp"
#include "logical_device.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{
    LutEffect::LutEffect(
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
        // The shader only reads the pixel, the lookup is the same stage other effects can take over
        outputStages.lut = std::make_shared<LutStage>(pLogicalDevice, pConfig);
        for (const EffectParamDesc& p : getParamDescs())
            m_paramValues[p.key] = outputStages.lut->getParam(p.key);

        vertexCode             = decompressShaderCached(full_screen_triangle_vert);
        fragmentCode           = decompressShaderCached(outputStages.hdr ? lut_hdr_frag : lut_frag);
        this->pushConstantSize = 0;

        const auto colorSpaceMode               = static_cast<int32_t>(getColorSpaceMode(format, colorSpace));
        const VkSpecializationMapEntry mapEntry = {.constantID = 65535, .offset = 0, .size = sizeof(colorSpaceMode)};
        VkSpecializationInfo specializationInfo = {
            .mapEntryCount = 1, .pMapEntries = &mapEntry, .dataSize = sizeof(colorSpaceMode), .pData = &colorSpaceMode};

        pVertexSpecInfo   = nullptr;
        pFragmentSpecInfo = &specializationInfo;

        init(pLogicalDevice, format, imageExtent, std::move(inputImages), std::move(outputImages), pConfig);
    }
} // namespace vkBasalt
