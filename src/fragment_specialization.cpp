#include "fragment_specialization.hpp"

#include "config.hpp"
#include "effect_params.hpp"
#include "format.hpp"
#include "output_stages.hpp"

namespace vkBasalt
{
    bool wantsFastPq(Config* pConfig, VkFormat format)
    {
        if (isFloatFormat(format)) return false;
        return !pConfig || pConfig->getOption<bool>("hdrFastPq", true);
    }

    void FragmentSpecialization::addUnlessPresent(uint32_t id, const void* value, size_t size)
    {
        for (const VkSpecializationMapEntry& e : m_entries) {
            if (e.constantID == id) return;
        }
        m_entries.push_back({.constantID = id, .offset = static_cast<uint32_t>(m_data.size()), .size = size});
        const auto* bytes = static_cast<const uint8_t*>(value);
        m_data.insert(m_data.end(), bytes, bytes + size);
    }

    VkSpecializationInfo* FragmentSpecialization::extend(
        const VkSpecializationInfo* pInfo,
        VkFormat format,
        VkExtent2D imageExtent,
        Config* pConfig,
        const OutputStages& stages)
    {
        if (pInfo) {
            const auto* data = static_cast<const uint8_t*>(pInfo->pData);
            m_data.assign(data, data + pInfo->dataSize);
            m_entries.assign(pInfo->pMapEntries, pInfo->pMapEntries + pInfo->mapEntryCount);
        }

        const float pixelWidth  = 1.0f / static_cast<float>(imageExtent.width);
        const float pixelHeight = 1.0f / static_cast<float>(imageExtent.height);
        const int32_t fastPq    = wantsFastPq(pConfig, format) ? 1 : 0;
        addUnlessPresent(65528, &pixelWidth, sizeof(pixelWidth));
        addUnlessPresent(65529, &pixelHeight, sizeof(pixelHeight));
        addUnlessPresent(65530, &fastPq, sizeof(fastPq));

        if (stages.clarity) {
            constexpr uint32_t kIdBase = 65500; // CLARITY_ID_BASE in hdr_output_begin.h
            for (const EffectParamDesc& p : stages.clarity->getParamDescs()) {
                const uint32_t id  = kIdBase + static_cast<uint32_t>(p.specId);
                const double value = stages.clarity->getParam(p.key);
                if (p.type == ParamType::Float) {
                    const auto f = static_cast<float>(value);
                    addUnlessPresent(id, &f, sizeof(f));
                } else {
                    const auto i = static_cast<int32_t>(value);
                    addUnlessPresent(id, &i, sizeof(i));
                }
            }
            const auto pixelOffset = static_cast<float>(stages.clarity->getParam("clarityPixelOffset"));
            const float nearX      = pixelOffset * pixelWidth;
            const float nearY      = pixelOffset * pixelHeight;
            const float farX       = nearX * kFarOffsetScale;
            const float farY       = nearY * kFarOffsetScale;
            addUnlessPresent(kIdBase + 9, &nearX, sizeof(nearX));
            addUnlessPresent(kIdBase + 10, &nearY, sizeof(nearY));
            addUnlessPresent(kIdBase + 11, &farX, sizeof(farX));
            addUnlessPresent(kIdBase + 12, &farY, sizeof(farY));
        }

        if (stages.lut) {
            const int32_t lutSize = stages.lut->size();
            addUnlessPresent(65523, &lutSize, sizeof(lutSize));
            for (const EffectParamDesc& p : LutStage::paramDescs()) {
                if (p.specId < 0) continue;
                const auto value = static_cast<float>(stages.lut->getParam(p.key));
                addUnlessPresent(static_cast<uint32_t>(p.specId), &value, sizeof(value));
            }
        }

        if (const HdrOutput* hdrOutput = stages.hdr.get()) {
            const int32_t toneMapper = hdrOutput->toneMapperMode();
            const int32_t highlights = hdrOutput->expandsHighlights() ? 1 : 0;
            addUnlessPresent(65532, &toneMapper, sizeof(toneMapper));
            addUnlessPresent(65531, &highlights, sizeof(highlights));

            const float peakNits        = hdrOutput->peakNits();
            const int32_t applyGain     = hdrOutput->appliesGain() ? 1 : 0;
            const int32_t highlightClip = hdrOutput->clipsHighlights() ? 1 : 0;
            const float displayCodeNits = hdrOutput->displayCodeNits();
            addUnlessPresent(65524, &displayCodeNits, sizeof(displayCodeNits));
            addUnlessPresent(65527, &peakNits, sizeof(peakNits));
            addUnlessPresent(65526, &applyGain, sizeof(applyGain));
            addUnlessPresent(65525, &highlightClip, sizeof(highlightClip));
        }

        m_info = {
            .mapEntryCount = static_cast<uint32_t>(m_entries.size()),
            .pMapEntries   = m_entries.data(),
            .dataSize      = m_data.size(),
            .pData         = m_data.data()};
        return &m_info;
    }
} // namespace vkBasalt
