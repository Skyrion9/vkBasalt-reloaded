#include "effect_crystalclear.hpp"
#include "effect_params.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <math.h>
#include <vulkan/vulkan_core.h>

#include "config.hpp"
#include "effect.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "shader_sources.hpp"
#include "format.hpp"

namespace vkBasalt
{

    const std::unordered_map<std::string, double>* CrystalClearEffect::getPresetValues(const std::string& preset) const
    {
        const auto it = getPresetTable().find(preset);
        return it != getPresetTable().end() ? &it->second : nullptr;
    }

    CrystalClearEffect::CrystalClearEffect(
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

        Logger::debug("in creating CrystalClearEffect");

        vertexCode   = decompressShaderCached(full_screen_triangle_vert);
        fragmentCode = decompressShaderCached(pickFp16Shader(
            pLogicalDevice, pConfig, "crystalclear",
            pickOutputShader(
                outputStages, crystalclear_frag, crystalclear_hdr_frag, crystalclear_lut_frag,
                crystalclear_lut_hdr_frag),
            pickOutputShader(
                outputStages, crystalclear_fp16_frag, crystalclear_fp16_hdr_frag, crystalclear_fp16_lut_frag,
                crystalclear_fp16_lut_hdr_frag),
            &m_usesFp16));

        this->pushConstantSize = 0;
        needsUniformBuffer     = true;
        uniformSize            = sizeof(FrameData);

        // devfav falls back to raw defaults by design
        auto preset = pConfig->getOption<std::string>("crystalclearPreset", "devfav");
        Logger::debug("CrystalClear Preset: " + preset);
        {
            int idx = 0;
            for (const auto& p : getParamDescs()) {
                if (p.key == "crystalclearPreset") {
                    for (size_t ci = 0; ci < p.comboOptions.size(); ci++) {
                        if (preset == p.comboOptions[ci]) {
                            idx = static_cast<int>(ci);
                            break;
                        }
                    }
                    break;
                }
            }
            m_paramValues["crystalclearPreset"] = static_cast<double>(idx);
        }

        const auto& presetTable = getPresetTable();
        auto presetIt           = presetTable.find(preset);

        ColorSpaceMode csm = getColorSpaceMode(format, colorSpace);

        // Read config, apply presets once, clamp, write to specData by offset, and build mapEntries
        const auto& params = getParamDescs();

        std::vector<std::string_view> notFromPreset = {"crystalclearPreset"};
        if (pConfig->crystalClearAaReplacesFxaa()) notFromPreset.emplace_back("crystalclearEnableAA");
        applyPresetBaseline(
            pConfig, params, presetIt != presetTable.end() ? &presetIt->second : nullptr, preset,
            "crystalclearPresetApplied", notFromPreset);

        CrystalClearSpecData specData = {};
        std::vector<VkSpecializationMapEntry> mapEntries;
        mapEntries.reserve(params.size());

        loadSpecParams(pConfig, params, &specData, mapEntries, m_paramValues, [&](const EffectParamDesc& p) {
            return p.key == "crystalclearPixelOffset"
                       ? legacyPixelOffset(pConfig, "crystalclearBilateralRadius", "crystalclearBilateralOffset", 2.5f)
                       : p.defaultVal;
        });

        {
            float shadowNeutral = (specData.stShadowR + specData.stShadowG + specData.stShadowB) * 0.33333333f;
            specData.stShadowR -= shadowNeutral;
            specData.stShadowG -= shadowNeutral;
            specData.stShadowB -= shadowNeutral;

            float highNeutral = (specData.stHighR + specData.stHighG + specData.stHighB) * 0.33333333f;
            specData.stHighR -= highNeutral;
            specData.stHighG -= highNeutral;
            specData.stHighB -= highNeutral;
        }

        mapEntries.push_back(
            {.constantID = 78, .offset = offsetof(CrystalClearSpecData, step1_x), .size = sizeof(float)});
        mapEntries.push_back(
            {.constantID = 79, .offset = offsetof(CrystalClearSpecData, step1_y), .size = sizeof(float)});
        mapEntries.push_back(
            {.constantID = 80, .offset = offsetof(CrystalClearSpecData, step2_x), .size = sizeof(float)});
        mapEntries.push_back(
            {.constantID = 81, .offset = offsetof(CrystalClearSpecData, step2_y), .size = sizeof(float)});
        mapEntries.push_back(
            {.constantID = 82, .offset = offsetof(CrystalClearSpecData, pixelSize_x), .size = sizeof(float)});
        mapEntries.push_back(
            {.constantID = 83, .offset = offsetof(CrystalClearSpecData, pixelSize_y), .size = sizeof(float)});

        specData.colorSpaceMode = static_cast<int32_t>(csm);
        mapEntries.push_back(
            {.constantID = 65535, .offset = offsetof(CrystalClearSpecData, colorSpaceMode), .size = sizeof(int32_t)});

        float texelSizeX = 1.0f / static_cast<float>(imageExtent.width);
        float texelSizeY = 1.0f / static_cast<float>(imageExtent.height);

        specData.step1_x     = specData.pixelOffset * texelSizeX;
        specData.step1_y     = specData.pixelOffset * texelSizeY;
        specData.step2_x     = specData.step1_x * kFarOffsetScale;
        specData.step2_y     = specData.step1_y * kFarOffsetScale;
        specData.pixelSize_x = texelSizeX;
        specData.pixelSize_y = texelSizeY;

        VkSpecializationInfo specializationInfo;
        specializationInfo.mapEntryCount = static_cast<uint32_t>(mapEntries.size());
        specializationInfo.pMapEntries   = mapEntries.data();
        specializationInfo.dataSize      = sizeof(CrystalClearSpecData);
        specializationInfo.pData         = &specData;

        pVertexSpecInfo   = nullptr;
        pFragmentSpecInfo = &specializationInfo;

        init(pLogicalDevice, format, imageExtent, std::move(inputImages), std::move(outputImages), pConfig);
    }

    CrystalClearEffect::~CrystalClearEffect() = default;

    void CrystalClearEffect::updateEffect(uint32_t imageIndex)
    {
        // Each image has its own UBO slot, so this never races a frame still in flight for another image.
        if (auto* data = static_cast<FrameData*>(uniformSlot(imageIndex))) {
            data->frameCounter = m_frameCounter++;
        }
    }

} // namespace vkBasalt
