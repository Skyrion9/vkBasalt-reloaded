#include "hdr_output.hpp"

#include <algorithm>
#include <cmath>

#include "config.hpp"
#include "effect_hdr_debug.hpp"
#include "effect_nit_calibration.hpp"
#include "effect_params.hpp"
#include "format.hpp"
#include "hdr_detect.hpp"
#include "image_view.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"

namespace vkBasalt
{
    // ST 2084 encode, 1.0 = 100 nits
    static float linearToPq(float c)
    {
        const float l = std::pow(std::clamp(c / 100.0f, 0.0f, 1.0f), 0.1593017578125f);
        return std::pow((0.8359375f + 18.8515625f * l) / (1.0f + 18.6875f * l), 78.84375f);
    }

    VkFormat HdrOutput::analysisViewFormat(VkFormat format, VkColorSpaceKHR colorSpace, bool autoHdrActive)
    {
        // CreateSwapchainKHR guarantees the _SRGB format in the images' view list under Auto HDR. Formats without an sRGB
        // twin (10 bit SDR) come back unchanged and keep the shader decode.
        const bool sdrSource = getColorSpaceMode(format, colorSpace) == ColorSpaceMode::SDR_SRGB;
        return (autoHdrActive && sdrSource) ? convertToSRGB(format) : format;
    }

    HdrOutput::HdrOutput(const Info& info) :
        pLogicalDevice(info.pLogicalDevice), m_pConfig(info.pConfig), m_monitorName(info.monitorName),
        m_destFormat(info.destFormat), m_toneMapperMode(0)
    {
        for (const auto& p : NitCalibrationEffect::getCalibrationParams()) {
            if (p.key == "hdrToneMapper") {
                m_toneMapperMode = static_cast<int32_t>(readParamValue(m_pConfig, p, p.defaultVal));
            }
        }

        m_expandsHighlights         = AutoHdrAnalyzer::readHighlightStrength(m_pConfig) > 0.0f;
        const auto imageCount       = static_cast<uint32_t>(info.inputImages.size());
        const ColorSpaceMode srcCsm = getColorSpaceMode(info.sourceFormat, info.sourceColorSpace);
        const bool adaptive         = m_pConfig->getOption<bool>("hdrAdaptive", true)
                                      && (info.autoHdrActive || srcCsm != ColorSpaceMode::SDR_SRGB);
        if (!adaptive) {
            createFixedMetrics(imageCount);
            return;
        }

        const VkFormat viewFormat  = analysisViewFormat(info.sourceFormat, info.sourceColorSpace, info.autoHdrActive);
        const bool hardwareDecoded = info.autoHdrActive && srcCsm == ColorSpaceMode::SDR_SRGB && isSRGB(viewFormat);
        // The fast tone mapper takes a quarter of the samples, enough for an average and P99 on small GPUs.
        const int32_t sampleStride    = (m_toneMapperMode == kToneMapperFast) ? 4 : 2;
        const int32_t calibrationMode = (!info.autoHdrActive && info.passthrough) ? 1 : 0;

        m_analyzer = std::make_unique<AutoHdrAnalyzer>(
            pLogicalDevice, info.imageExtent, imageCount, m_pConfig, static_cast<int32_t>(srcCsm), hardwareDecoded,
            sampleStride, calibrationMode, m_monitorName);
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

        // Create fixed metrics buffer (DEVICE_LOCAL for optimal GPU cache behavior)
        VkBufferCreateInfo bufInfo = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufInfo.size               = 32;
        bufInfo.usage              = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        pLogicalDevice->vkd.CreateBuffer(pLogicalDevice->device, &bufInfo, nullptr, &m_fixedBuffer);
        VkMemoryRequirements memReqs;
        pLogicalDevice->vkd.GetBufferMemoryRequirements(pLogicalDevice->device, m_fixedBuffer, &memReqs);
        VkMemoryAllocateInfo allocInfo = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocInfo.allocationSize       = memReqs.size;

        auto findMemType = [&](uint32_t typeBits, VkMemoryPropertyFlags props) -> uint32_t {
            for (uint32_t i = 0; i < pLogicalDevice->memoryProperties.memoryTypeCount; i++) {
                if ((typeBits & (1 << i))
                    && (pLogicalDevice->memoryProperties.memoryTypes[i].propertyFlags & props) == props)
                    return i;
            }
            return 0;
        };

        allocInfo.memoryTypeIndex = findMemType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        pLogicalDevice->vkd.AllocateMemory(pLogicalDevice->device, &allocInfo, nullptr, &m_fixedMemory);
        pLogicalDevice->vkd.BindBufferMemory(pLogicalDevice->device, m_fixedBuffer, m_fixedMemory, 0);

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

    VkDescriptorSetLayout HdrOutput::metricsSetLayout() const
    {
        return m_analyzer ? m_analyzer->getMetricsSetLayout() : m_fixedSetLayout;
    }

    VkDescriptorSet HdrOutput::metricsSet(uint32_t imageIndex) const
    {
        return m_analyzer ? m_analyzer->getMetricsDescriptorSet(imageIndex) : m_fixedSets[imageIndex];
    }

    void HdrOutput::recordFixedMetrics(VkCommandBuffer commandBuffer)
    {
        DisplayHdrInfo detected = detectDisplayHdrCalibration(m_pConfig, m_monitorName);
        float fallbackWhite     = (detected.detected && detected.sdrWhitePointNits > 0.0f) ? detected.sdrWhitePointNits
                                                                                           : kDefaultSdrWhiteNits;
        float fallbackPeak =
            (detected.detected && detected.peakBrightnessNits > 0.0f) ? detected.peakBrightnessNits : 1000.0f;

        const float white = m_pConfig->getOption<float>("sdrWhitePointNits", fallbackWhite) * 0.01f;
        const float peak  = m_pConfig->getOption<float>("hdrPeakNits", fallbackPeak) * 0.01f;
        const float highlight = AutoHdrAnalyzer::readHighlightStrength(m_pConfig) * std::max(peak - white, 0.0f);
        // Without the analyzer the game's peak is unknown, 1000 nits is the most common mastering peak. It only matters when
        // the display is dimmer than that. 203 nits is the reference white the calibration gain is relative to.
        const float contentPeak = std::max(10.0f, peak) * white / 2.03f;
        // Same layout as the metrics the reduce shader writes; [5] contentPeakPq, [6] fastCompression, [7] highlightGain.
        const float values[8] = {
            white, peak, 1.0f, 0.0f, 0.0f, linearToPq(contentPeak), white * white / (4.0f * peak), highlight};
        pLogicalDevice->vkd.CmdUpdateBuffer(commandBuffer, m_fixedBuffer, 0, 32, values);

        VkBufferMemoryBarrier initBarrier = {};
        initBarrier.sType                 = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        initBarrier.srcAccessMask         = VK_ACCESS_TRANSFER_WRITE_BIT;
        initBarrier.dstAccessMask         = VK_ACCESS_SHADER_READ_BIT;
        initBarrier.srcQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
        initBarrier.dstQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
        initBarrier.buffer                = m_fixedBuffer;
        initBarrier.offset                = 0;
        initBarrier.size                  = 32;
        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 1,
            &initBarrier, 0, nullptr);
    }

    void HdrOutput::recordAnalysis(VkCommandBuffer commandBuffer, uint32_t imageIndex)
    {
        if (!m_analyzer) {
            // DEVICE_LOCAL, so it is filled by the first command buffer recorded
            if (!m_fixedInitialized) recordFixedMetrics(commandBuffer);
            m_fixedInitialized = true;
            return;
        }

        m_analyzer->recordCommands(commandBuffer, m_analysisViews[imageIndex], imageIndex);

        // Compute SSBO write -> fragment SSBO read
        VkMemoryBarrier memBarrier = {
            .sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
        pLogicalDevice->vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1,
            &memBarrier, 0, nullptr, 0, nullptr);
    }

    void HdrOutput::update(VkSwapchainKHR swapchain, uint32_t imageIndex)
    {
        // Read back even without HDR metadata support: the AutoHDR tab shows the same cached metrics.
        if (m_analyzer) {
            m_analyzer->readbackMetrics(imageIndex);
            m_analyzer->updateFrameSlot(imageIndex);
        }
        if (!pLogicalDevice->supportsHdrMetadata) return;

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

    VkSpecializationInfo* HdrSpecialization::extend(const VkSpecializationInfo* pInfo, const HdrOutput& hdrOutput)
    {
        if (pInfo) {
            const auto* data = static_cast<const uint8_t*>(pInfo->pData);
            m_data.assign(data, data + pInfo->dataSize);
            m_entries.assign(pInfo->pMapEntries, pInfo->pMapEntries + pInfo->mapEntryCount);
        }
        const auto addUnlessPresent = [this](uint32_t id, int32_t value) {
            for (const VkSpecializationMapEntry& e : m_entries) {
                if (e.constantID == id) return;
            }
            m_entries.push_back(
                {.constantID = id, .offset = static_cast<uint32_t>(m_data.size()), .size = sizeof(value)});
            const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
            m_data.insert(m_data.end(), bytes, bytes + sizeof(value));
        };
        // Constants of hdr_output.h
        addUnlessPresent(65532, hdrOutput.toneMapperMode());
        addUnlessPresent(65531, hdrOutput.expandsHighlights() ? 1 : 0);

        m_info = {
            .mapEntryCount = static_cast<uint32_t>(m_entries.size()),
            .pMapEntries   = m_entries.data(),
            .dataSize      = m_data.size(),
            .pData         = m_data.data()};
        return &m_info;
    }
} // namespace vkBasalt
