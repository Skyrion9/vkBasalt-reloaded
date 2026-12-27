#include "hdr_output.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "config.hpp"
#include "effect_hdr_debug.hpp"
#include "effect_nit_calibration.hpp"
#include "effect_params.hpp"
#include "format.hpp"
#include "hdr_detect.hpp"
#include "image_view.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "memory.hpp"
#include "pq.hpp"

namespace vkBasalt
{
    bool HdrOutput::calibrationOff(Config* pConfig)
    {
        return pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough") == "off";
    }

    bool HdrOutput::calibrationPassthrough(Config* pConfig)
    {
        const auto mode = pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
        return mode == "passthrough" || mode == "off" || (mode == "manual" && g_manualCalibrationPaused.load());
    }

    bool HdrOutput::wantsGain(Config* pConfig, bool autoHdrActive)
    {
        if (autoHdrActive || !calibrationPassthrough(pConfig)) return true;
        return pConfig->getOption<bool>("hdrAdaptive", true)
               && AutoHdrAnalyzer::readEyeAdaptation(pConfig, true) > 0.0f;
    }

    VkFormat HdrOutput::analysisViewFormat(VkFormat format, VkColorSpaceKHR colorSpace, bool autoHdrActive)
    {
        // CreateSwapchainKHR guarantees the _SRGB format in the images' view list under Auto HDR. Formats without an sRGB
        // twin (10 bit SDR) come back unchanged and keep the shader decode.
        const bool sdrSource = getColorSpaceMode(format, colorSpace) == ColorSpaceMode::SDR_SRGB;
        return (autoHdrActive && sdrSource) ? convertToSRGB(format) : format;
    }

    HdrOutput::HdrOutput(const Info& info) :
        pLogicalDevice(info.pLogicalDevice), m_pConfig(info.pConfig->shared_from_this()), m_peakNits(info.peak.nits),
        m_displayCodeNits(info.peak.codeNits),
        m_passthrough(!info.autoHdrActive && calibrationPassthrough(info.pConfig)),
        m_appliesGain(wantsGain(info.pConfig, info.autoHdrActive)), m_destFormat(info.destFormat), m_toneMapperMode(0)
    {
        for (const auto& p : NitCalibrationEffect::getCalibrationParams()) {
            if (p.key == "hdrToneMapper") {
                m_toneMapperMode = static_cast<int32_t>(readParamValue(m_pConfig.get(), p, p.defaultVal));
            } else if (p.key == "hdrHighlightRollOff") {
                m_clipsHighlights = readParamValue(m_pConfig.get(), p, p.defaultVal) != 0.0;
            }
        }

        m_tuningRevision            = g_hdrTuningRevision.load(std::memory_order_relaxed);
        m_expandsHighlights         = AutoHdrAnalyzer::readHighlightStrength(m_pConfig.get()) > 0.0f;
        const auto imageCount       = static_cast<uint32_t>(info.inputImages.size());
        const ColorSpaceMode srcCsm = getColorSpaceMode(info.sourceFormat, info.sourceColorSpace);
        m_nativeHdr                 = srcCsm != ColorSpaceMode::SDR_SRGB;
        // Calibration off: only the encoding changes, levels above the display's peak are cut like the display would
        const bool untouched = m_nativeHdr && calibrationOff(m_pConfig.get());
        if (untouched) m_clipsHighlights = true;
        const bool adaptive =
            m_pConfig->getOption<bool>("hdrAdaptive", true) && (info.autoHdrActive || m_nativeHdr) && !untouched;
        if (!adaptive) {
            createFixedMetrics(imageCount);
            return;
        }

        const VkFormat viewFormat  = analysisViewFormat(info.sourceFormat, info.sourceColorSpace, info.autoHdrActive);
        const bool hardwareDecoded = info.autoHdrActive && srcCsm == ColorSpaceMode::SDR_SRGB && isSRGB(viewFormat);
        // The fast tone mapper takes a quarter of the samples, enough for an average and P99 on small GPUs.
        const int32_t sampleStride    = (m_toneMapperMode == kToneMapperFast) ? 4 : 2;
        const int32_t calibrationMode = m_passthrough ? 1 : 0;

        m_analyzer = std::make_unique<AutoHdrAnalyzer>(
            pLogicalDevice, info.imageExtent, imageCount, m_pConfig.get(), static_cast<int32_t>(srcCsm),
            hardwareDecoded, sampleStride, m_peakNits, calibrationMode);
        // SAMPLED only: the fake images carry STORAGE, which _SRGB views don't support
        // (VUID-VkImageViewCreateInfo-usage-02275).
        for (VkImage image : info.inputImages) {
            m_analysisViews.push_back(createImageView(
                pLogicalDevice, image, viewFormat, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_USAGE_SAMPLED_BIT));
        }
        m_analyzer->updateInputViews(m_analysisViews);
    }

    HdrOutput::~HdrOutput()
    {
        for (VkImageView view : m_analysisViews)
            pLogicalDevice->vkd.DestroyImageView(pLogicalDevice->device, view, nullptr);
        if (m_fixedBuffer) pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, m_fixedBuffer, nullptr);
        if (m_fixedMemory) pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_fixedMemory, nullptr);
        if (m_fixedSetLayout)
            pLogicalDevice->vkd.DestroyDescriptorSetLayout(pLogicalDevice->device, m_fixedSetLayout, nullptr);
        if (m_fixedPool) pLogicalDevice->vkd.DestroyDescriptorPool(pLogicalDevice->device, m_fixedPool, nullptr);
    }

    void HdrOutput::createFixedMetrics(uint32_t imageCount)
    {
        // Create fixed metrics set layout
        std::vector<VkDescriptorSetLayoutBinding> metBindings(1);
        metBindings[0] = {
            .binding            = 0,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_FRAGMENT_BIT,
            .pImmutableSamplers = nullptr};
        VkDescriptorSetLayoutCreateInfo metLayoutInfo = {
            .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext        = nullptr,
            .flags        = 0,
            .bindingCount = 1,
            .pBindings    = metBindings.data()};
        pLogicalDevice->vkd.CreateDescriptorSetLayout(
            pLogicalDevice->device, &metLayoutInfo, nullptr, &m_fixedSetLayout);

        // Written once here, so every frame finds the values and needs no barrier. In video memory where the CPU can reach it.
        VkBufferCreateInfo bufInfo = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufInfo.size               = sizeof(m_fixedMetrics);
        bufInfo.usage              = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        pLogicalDevice->vkd.CreateBuffer(pLogicalDevice->device, &bufInfo, nullptr, &m_fixedBuffer);
        VkMemoryRequirements memReqs;
        pLogicalDevice->vkd.GetBufferMemoryRequirements(pLogicalDevice->device, m_fixedBuffer, &memReqs);
        VkMemoryAllocateInfo allocInfo = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocInfo.allocationSize       = memReqs.size;

        constexpr VkMemoryPropertyFlags kHostMemory =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        allocInfo.memoryTypeIndex =
            findMemoryType(pLogicalDevice, memReqs.memoryTypeBits, kHostMemory | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocInfo.memoryTypeIndex == kNoMemoryType)
            allocInfo.memoryTypeIndex = findMemoryTypeIndex(pLogicalDevice, memReqs.memoryTypeBits, kHostMemory);
        VkResult result =
            pLogicalDevice->vkd.AllocateMemory(pLogicalDevice->device, &allocInfo, nullptr, &m_fixedMemory);
        ASSERT_VULKAN(result);
        pLogicalDevice->vkd.BindBufferMemory(pLogicalDevice->device, m_fixedBuffer, m_fixedMemory, 0);
        writeFixedMetrics();

        // Create descriptor pool and sets
        VkDescriptorPoolSize poolSize = {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = imageCount};
        VkDescriptorPoolCreateInfo poolInfo = {
            .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .pNext         = nullptr,
            .flags         = 0,
            .maxSets       = imageCount,
            .poolSizeCount = 1,
            .pPoolSizes    = &poolSize};
        pLogicalDevice->vkd.CreateDescriptorPool(pLogicalDevice->device, &poolInfo, nullptr, &m_fixedPool);

        m_fixedSets.resize(imageCount);
        std::vector<VkDescriptorSetLayout> layouts(imageCount, m_fixedSetLayout);
        VkDescriptorSetAllocateInfo allocSetInfo = {
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .pNext              = nullptr,
            .descriptorPool     = m_fixedPool,
            .descriptorSetCount = imageCount,
            .pSetLayouts        = layouts.data()};
        pLogicalDevice->vkd.AllocateDescriptorSets(pLogicalDevice->device, &allocSetInfo, m_fixedSets.data());

        VkDescriptorBufferInfo bufInfoDesc = {.buffer = m_fixedBuffer, .offset = 0, .range = VK_WHOLE_SIZE};
        for (size_t i = 0; i < imageCount; i++) {
            VkWriteDescriptorSet write = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_fixedSets[i],
                .dstBinding       = 0,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &bufInfoDesc,
                .pTexelBufferView = nullptr};
            pLogicalDevice->vkd.UpdateDescriptorSets(pLogicalDevice->device, 1, &write, 0, nullptr);
        }
    }

    void HdrOutput::writeFixedMetrics()
    {
        const float white     = resolveWhiteNits(m_pConfig.get(), m_nativeHdr) * 0.01f;
        const float peak      = m_peakNits * 0.01f;
        const float highlight = AutoHdrAnalyzer::readHighlightStrength(m_pConfig.get()) * std::max(peak - white, 0.0f);
        // Without the analyzer the game's peak is unknown, 1000 nits is the most common mastering peak. It only matters when
        // the display is dimmer than that. 203 nits is the reference white the calibration gain is relative to. In
        // passthrough the game is expected to be set up for the display, so only what exceeds it is cut.
        const float contentPeak = m_passthrough ? peak : std::max(10.0f, peak) * white / 2.03f;
        // Same layout as the metrics the reduce shader writes; [5] contentPeakPq, [6] fastCompression, [7] highlightGain, [9] nativeGain.
        m_fixedMetrics = {
            white,
            peak,
            1.0f,
            0.0f,
            0.0f,
            linearToPq(contentPeak),
            white * white / (4.0f * peak),
            highlight,
            0.0f,
            m_passthrough ? 1.0f : white / 2.03f};
        void* data = nullptr;
        VkResult result =
            pLogicalDevice->vkd.MapMemory(pLogicalDevice->device, m_fixedMemory, 0, sizeof(m_fixedMetrics), 0, &data);
        ASSERT_VULKAN(result);
        std::memcpy(data, m_fixedMetrics.data(), sizeof(m_fixedMetrics));
        pLogicalDevice->vkd.UnmapMemory(pLogicalDevice->device, m_fixedMemory);
    }

    bool HdrOutput::canTuneLive() const
    {
        return m_analyzer && m_expandsHighlights == (AutoHdrAnalyzer::readHighlightStrength(m_pConfig.get()) > 0.0f)
               && m_appliesGain == wantsGain(m_pConfig.get(), !m_nativeHdr);
    }

    HdrStatus HdrOutput::status() const
    {
        using A = AutoHdrAnalyzer;
        HdrStatus s;
        if (m_analyzer) {
            s = m_analyzer->status();
            if (!s.ready) return s;
        } else {
            s.ready       = true;
            s.nativeHdr   = m_nativeHdr;
            s.passthrough = m_passthrough;
            s.whitePoint  = m_fixedMetrics[A::TargetWhite] * 100.0f;
            s.white       = s.whitePoint;
            s.peak        = m_peakNits;
            if (!m_nativeHdr) s.highlights = m_fixedMetrics[A::HighlightGain] * 100.0f;
            s.highlightStrength = A::readHighlightStrength(m_pConfig.get());
        }
        const A::Metrics& m = m_analyzer ? m_analyzer->metrics() : m_fixedMetrics;

        if (m_nativeHdr) {
            // Only measured for the roll off
            if (m_analyzer && !m_clipsHighlights) s.gamePeak = pqToLinear(m[A::ContentPeakPq]) * 100.0f;
        } else {
            // expandSdr in hdr_output.h for pure white
            const float lifted = s.white + s.highlights;
            s.shownWhite       = lifted * s.peak / (s.peak + std::max(s.white - s.peak, 0.0f));
            if (m_toneMapperMode == kToneMapperFast)
                s.shownWhite = std::min(s.shownWhite, lifted - m[A::FastCompression] * 100.0f);
        }
        return s;
    }

    std::optional<AutoHdrCurve> HdrOutput::autoHdrCurve() const
    {
        using A = AutoHdrAnalyzer;
        if (m_nativeHdr || (m_analyzer && !m_analyzer->status().ready)) return std::nullopt;
        const A::Metrics& m = m_analyzer ? m_analyzer->metrics() : m_fixedMetrics;
        return AutoHdrCurve{
            .targetWhite     = m[A::TargetWhite],
            .targetPeak      = m[A::TargetPeak],
            .highlightGain   = m_expandsHighlights ? m[A::HighlightGain] : 0.0f,
            .fastCompression = m[A::FastCompression],
            .fast            = m_toneMapperMode == kToneMapperFast};
    }

    VkDescriptorSetLayout HdrOutput::metricsSetLayout() const
    {
        return m_analyzer ? m_analyzer->getMetricsSetLayout() : m_fixedSetLayout;
    }

    VkDescriptorSet HdrOutput::metricsSet(uint32_t imageIndex) const
    {
        return m_analyzer ? m_analyzer->getMetricsDescriptorSet(imageIndex) : m_fixedSets[imageIndex];
    }

    void HdrOutput::recordAnalysis(VkCommandBuffer commandBuffer, uint32_t imageIndex)
    {
        if (!m_analyzer) return; // the fixed metrics never change

        m_analyzer->recordCommands(commandBuffer, m_analysisViews[imageIndex], imageIndex);

        // Compute SSBO write -> fragment SSBO read, and the copied metrics -> readbackMetrics on the CPU
        VkMemoryBarrier memBarrier = {
            .sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT};
        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memBarrier, 0, nullptr, 0,
            nullptr);
    }

    void HdrOutput::update(VkSwapchainKHR swapchain, uint32_t imageIndex)
    {
        // Read back even without HDR metadata support: the AutoHDR tab shows the same cached metrics.
        if (m_analyzer) {
            const uint32_t revision = g_hdrTuningRevision.load(std::memory_order_relaxed);
            if (revision != m_tuningRevision) {
                m_tuningRevision = revision;
                m_analyzer->readTuning(m_pConfig.get());
            }
            m_analyzer->readbackMetrics(imageIndex);
            m_analyzer->updateFrameSlot(imageIndex);
        }
        // The metadata describes HDR10 images. An image encoded for the display has its own description.
        if (!pLogicalDevice->supportsHdrMetadata || m_displayCodeNits > 0.0f) return;

        float peak = 0.0f, white = 0.0f;
        bool updated = false;

        // Debug Tool Override
        if (g_hdrDebugToolActive.load()) {
            peak  = HdrDebugEffect::s_debugPeakNits.load();
            white = HdrDebugEffect::s_debugWhiteNits.load();

            // Always push in debug mode to ensure rapid A/B testing updates
            updated = true;
        } else if (m_analyzer) {
            updated = m_analyzer->getUpdatedMetadata(peak, white);
        }

        if (updated) {
            // KWin Sanitization (prevents fatal protocol errors and NaN crashes)
            if (std::isnan(peak) || peak <= 0.0f) peak = 1000.0f;
            if (std::isnan(white) || white <= 0.0f) white = 203.0f;

            peak  = std::max(peak, 1.0f);
            white = std::max(white, 0.1f);
            if (white >= peak) white = peak * 0.5f;
            float minLum = 0.0001f;
            if (minLum >= peak) minLum = peak * 0.0001f;

            VkHdrMetadataEXT hdrMeta          = {};
            hdrMeta.sType                     = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
            hdrMeta.displayPrimaryRed         = {.x = 0.708f, .y = 0.292f};
            hdrMeta.displayPrimaryGreen       = {.x = 0.170f, .y = 0.797f};
            hdrMeta.displayPrimaryBlue        = {.x = 0.131f, .y = 0.046f};
            hdrMeta.whitePoint                = {.x = 0.3127f, .y = 0.3290f};
            hdrMeta.maxLuminance              = peak;
            hdrMeta.minLuminance              = minLum;
            hdrMeta.maxContentLightLevel      = peak;
            hdrMeta.maxFrameAverageLightLevel = white;

            pLogicalDevice->vkd.SetHdrMetadataEXT(pLogicalDevice->device, 1, &swapchain, &hdrMeta);
        }
    }
} // namespace vkBasalt
