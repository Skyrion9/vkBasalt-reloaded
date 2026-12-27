#include "auto_hdr_analyzer.hpp"
#include "memory.hpp"

#include <cstring>
#include <algorithm>
#include <cmath>

#include "shader_sources.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "format.hpp"
#include "hdr_detect.hpp"

namespace vkBasalt
{

    VkBuffer AutoHdrAnalyzer::createBuffer(
        VkDeviceSize size, VkBufferUsageFlags usage, VkDeviceMemory& memory, VkMemoryPropertyFlags memProps)
    {
        VkBufferCreateInfo info = {};
        info.sType              = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size               = size;
        info.usage              = usage;
        info.sharingMode        = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buffer         = VK_NULL_HANDLE;
        if (pLogicalDevice->vkd.CreateBuffer(pLogicalDevice->device, &info, nullptr, &buffer) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        VkMemoryRequirements memReqs;
        pLogicalDevice->vkd.GetBufferMemoryRequirements(pLogicalDevice->device, buffer, &memReqs);
        VkMemoryAllocateInfo allocInfo = {};
        allocInfo.sType                = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocInfo.allocationSize       = memReqs.size;
        allocInfo.memoryTypeIndex      = findMemoryTypeIndex(pLogicalDevice, memReqs.memoryTypeBits, memProps);
        if (pLogicalDevice->vkd.AllocateMemory(pLogicalDevice->device, &allocInfo, nullptr, &memory) != VK_SUCCESS) {
            pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, buffer, nullptr);
            return VK_NULL_HANDLE;
        }
        pLogicalDevice->vkd.BindBufferMemory(pLogicalDevice->device, buffer, memory, 0);
        return buffer;
    }

    AutoHdrAnalyzer::AutoHdrAnalyzer(
        LogicalDevice* pDevice,
        VkExtent2D extent,
        uint32_t imageCount,
        Config* pConfig,
        int32_t sourceColorSpace,
        bool hardwareDecoded,
        int32_t sampleStride,
        float peakNits,
        int32_t calibrationMode) : pLogicalDevice(pDevice), m_imageCount(imageCount)
    {
        // 1. Populate Specialization Data
        m_accSpecData = {
            .width            = extent.width,
            .height           = extent.height,
            .hardwareDecoded  = hardwareDecoded ? 1 : 0,
            .stride           = sampleStride,
            .sourceColorSpace = sourceColorSpace};
        m_accSpecMapEntries = {
            {.constantID = 0, .offset = offsetof(AccumulateSpecData, width), .size = sizeof(uint32_t)},
            {.constantID = 1, .offset = offsetof(AccumulateSpecData, height), .size = sizeof(uint32_t)},
            {.constantID = 2, .offset = offsetof(AccumulateSpecData, hardwareDecoded), .size = sizeof(int32_t)},
            {.constantID = 3, .offset = offsetof(AccumulateSpecData, stride), .size = sizeof(int32_t)},
            {.constantID = 999, .offset = offsetof(AccumulateSpecData, sourceColorSpace), .size = sizeof(int32_t)}};
        m_accSpecInfo = {
            .mapEntryCount = static_cast<uint32_t>(m_accSpecMapEntries.size()),
            .pMapEntries   = m_accSpecMapEntries.data(),
            .dataSize      = sizeof(AccumulateSpecData),
            .pData         = &m_accSpecData};

        const bool nativeHdr = sourceColorSpace != static_cast<int32_t>(ColorSpaceMode::SDR_SRGB);
        m_redSpecData        = {
            .targetPeak       = peakNits * 0.01f,
            .calibrationMode  = calibrationMode,
            .sdrSource        = nativeHdr ? 0 : 1,
            .trackContentPeak = (nativeHdr && !readHighlightClip(pConfig)) ? 1 : 0};
        m_redSpecMapEntries = {
            {.constantID = 12, .offset = offsetof(ReduceSpecData, targetPeak), .size = sizeof(float)},
            {.constantID = 15, .offset = offsetof(ReduceSpecData, calibrationMode), .size = sizeof(int32_t)},
            {.constantID = 16, .offset = offsetof(ReduceSpecData, sdrSource), .size = sizeof(int32_t)},
            {.constantID = 18, .offset = offsetof(ReduceSpecData, trackContentPeak), .size = sizeof(int32_t)}};
        readTuning(pConfig);
        m_redSpecInfo = {
            .mapEntryCount = static_cast<uint32_t>(m_redSpecMapEntries.size()),
            .pMapEntries   = m_redSpecMapEntries.data(),
            .dataSize      = sizeof(ReduceSpecData),
            .pData         = &m_redSpecData};

        // 2. Create Buffers
        m_histogramBuffer = createBuffer(
            256 * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            m_histogramMemory);
        // Temporal buffer must be DEVICE_LOCAL for fast GPU side feedback loop, we initialize it via CmdUpdateBuffer on the first frame.
        m_temporalBuffer = createBuffer(
            16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, m_temporalMemory,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        m_metricsBuffer = createBuffer(
            kMetricsSlotSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, m_metricsMemory);

        // Staging buffer for CPU readback of dynamic HDR metadata
        // One slot per swapchain image: each frame copies into its own slot, so the CPU never reads memory an
        // in flight frame is still writing.
        m_stagingMetricsBuffer = createBuffer(
            kMetricsSlotSize * m_imageCount, VK_BUFFER_USAGE_TRANSFER_DST_BIT, m_stagingMetricsMemory,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        pLogicalDevice->vkd.MapMemory(
            pLogicalDevice->device, m_stagingMetricsMemory, 0, VK_WHOLE_SIZE, 0, &m_mappedMetrics);

        // Zero init to prevent reading uninitialized VRAM garbage on the first frame before the GPU copy completes.
        if (m_mappedMetrics) {
            std::memset(m_mappedMetrics, 0, kMetricsSlotSize * m_imageCount);
        }

        const uint32_t groupPixels = kAccumulateGroupSamples * static_cast<uint32_t>(sampleStride);
        m_accumulateGroups         = {
            .x = (extent.width + groupPixels - 1) / groupPixels,
            .y = (extent.height + groupPixels - 1) / groupPixels,
            .z = 1};

        const VkDeviceSize align =
            std::max<VkDeviceSize>(pLogicalDevice->physicalDeviceProperties.limits.minStorageBufferOffsetAlignment, 4);
        m_frameSlotStride = (sizeof(FrameSlot) + align - 1) / align * align;
        m_frameSlotBuffer = createBuffer(
            m_frameSlotStride * m_imageCount, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
            m_frameSlotMemory, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        pLogicalDevice->vkd.MapMemory(
            pLogicalDevice->device, m_frameSlotMemory, 0, VK_WHOLE_SIZE, 0, &m_mappedFrameSlots);
        // Every slot starts out measuring, so a submit before the first updateFrameSlot never reads empty metrics.
        const FrameSlot firstSlot = {
            .accumulate = m_accumulateGroups,
            .reduce     = {.x = 1, .y = 1, .z = 1},
            .deltaTime  = 0.1f,
            .tuning     = m_tuning};
        for (uint32_t i = 0; m_mappedFrameSlots && i < m_imageCount; i++) {
            std::memcpy(
                static_cast<uint8_t*>(m_mappedFrameSlots) + i * m_frameSlotStride, &firstSlot, sizeof(firstSlot));
        }

        // 3. Create Sampler
        VkSamplerCreateInfo samplerInfo = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.magFilter           = VK_FILTER_LINEAR;
        samplerInfo.minFilter           = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode          = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU        = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV        = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW        = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.maxLod              = 1.0f; // Required: maxLod=0 causes RADV to return zeros for 8 bit formats
        pLogicalDevice->vkd.CreateSampler(pLogicalDevice->device, &samplerInfo, nullptr, &m_sampler);

        // 4. Create Descriptor Set Layouts
        std::vector<VkDescriptorSetLayoutBinding> accBindings(2);
        accBindings[0] = {
            .binding            = 0,
            .descriptorType     = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr};
        accBindings[1] = {
            .binding            = 1,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr};
        VkDescriptorSetLayoutCreateInfo accLayoutInfo = {
            .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext        = nullptr,
            .flags        = 0,
            .bindingCount = 2,
            .pBindings    = accBindings.data()};
        pLogicalDevice->vkd.CreateDescriptorSetLayout(
            pLogicalDevice->device, &accLayoutInfo, nullptr, &m_accumulateSetLayout);

        std::vector<VkDescriptorSetLayoutBinding> redBindings(4);
        redBindings[0] = {
            .binding            = 0,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr};
        redBindings[1] = {
            .binding            = 1,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr};
        redBindings[2] = {
            .binding            = 2,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr};
        redBindings[3] = {
            .binding            = 3,
            .descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount    = 1,
            .stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr};
        VkDescriptorSetLayoutCreateInfo redLayoutInfo = {
            .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext        = nullptr,
            .flags        = 0,
            .bindingCount = 4,
            .pBindings    = redBindings.data()};
        pLogicalDevice->vkd.CreateDescriptorSetLayout(
            pLogicalDevice->device, &redLayoutInfo, nullptr, &m_reduceSetLayout);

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
            pLogicalDevice->device, &metLayoutInfo, nullptr, &m_metricsSetLayout);

        // 5. Descriptor Pool
        std::vector<VkDescriptorPoolSize> poolSizes = {
            {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = m_imageCount},
            {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = m_imageCount * 6}};
        VkDescriptorPoolCreateInfo poolInfo = {
            .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .pNext         = nullptr,
            .flags         = 0,
            .maxSets       = m_imageCount * 3,
            .poolSizeCount = static_cast<uint32_t>(poolSizes.size()),
            .pPoolSizes    = poolSizes.data()};
        pLogicalDevice->vkd.CreateDescriptorPool(pLogicalDevice->device, &poolInfo, nullptr, &m_descriptorPool);

        // 6. Allocate Descriptor Sets
        m_accumulateSets.resize(m_imageCount);
        m_reduceSets.resize(m_imageCount);
        m_metricsDescriptorSets.resize(m_imageCount);

        std::vector<VkDescriptorSetLayout> accLayouts(m_imageCount, m_accumulateSetLayout);
        std::vector<VkDescriptorSetLayout> redLayouts(m_imageCount, m_reduceSetLayout);
        std::vector<VkDescriptorSetLayout> metLayouts(m_imageCount, m_metricsSetLayout);

        VkDescriptorSetAllocateInfo allocInfo = {
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .pNext              = nullptr,
            .descriptorPool     = m_descriptorPool,
            .descriptorSetCount = m_imageCount,
            .pSetLayouts        = accLayouts.data()};
        pLogicalDevice->vkd.AllocateDescriptorSets(pLogicalDevice->device, &allocInfo, m_accumulateSets.data());
        allocInfo.pSetLayouts = redLayouts.data();
        pLogicalDevice->vkd.AllocateDescriptorSets(pLogicalDevice->device, &allocInfo, m_reduceSets.data());
        allocInfo.pSetLayouts = metLayouts.data();
        pLogicalDevice->vkd.AllocateDescriptorSets(pLogicalDevice->device, &allocInfo, m_metricsDescriptorSets.data());

        // 7. Write Static Descriptors
        VkDescriptorBufferInfo histBufInfo = {.buffer = m_histogramBuffer, .offset = 0, .range = VK_WHOLE_SIZE};
        VkDescriptorBufferInfo tempBufInfo = {.buffer = m_temporalBuffer, .offset = 0, .range = VK_WHOLE_SIZE};
        VkDescriptorBufferInfo metBufInfo  = {.buffer = m_metricsBuffer, .offset = 0, .range = VK_WHOLE_SIZE};

        for (uint32_t i = 0; i < m_imageCount; i++) {
            VkDescriptorBufferInfo slotBufInfo = {
                .buffer = m_frameSlotBuffer, .offset = i * m_frameSlotStride, .range = sizeof(FrameSlot)};

            VkWriteDescriptorSet redWrites[4] = {};
            redWrites[0]                      = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_reduceSets[i],
                .dstBinding       = 0,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &histBufInfo,
                .pTexelBufferView = nullptr};
            redWrites[1] = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_reduceSets[i],
                .dstBinding       = 1,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &tempBufInfo,
                .pTexelBufferView = nullptr};
            redWrites[2] = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_reduceSets[i],
                .dstBinding       = 2,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &metBufInfo,
                .pTexelBufferView = nullptr};
            redWrites[3] = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_reduceSets[i],
                .dstBinding       = 3,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &slotBufInfo,
                .pTexelBufferView = nullptr};
            pLogicalDevice->vkd.UpdateDescriptorSets(pLogicalDevice->device, 4, redWrites, 0, nullptr);

            VkWriteDescriptorSet metWrite = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_metricsDescriptorSets[i],
                .dstBinding       = 0,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &metBufInfo,
                .pTexelBufferView = nullptr};
            pLogicalDevice->vkd.UpdateDescriptorSets(pLogicalDevice->device, 1, &metWrite, 0, nullptr);

            VkWriteDescriptorSet accWrite = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_accumulateSets[i],
                .dstBinding       = 1,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo       = nullptr,
                .pBufferInfo      = &histBufInfo,
                .pTexelBufferView = nullptr};
            pLogicalDevice->vkd.UpdateDescriptorSets(pLogicalDevice->device, 1, &accWrite, 0, nullptr);
        }

        // 8. Shader Modules
        VkShaderModuleCreateInfo smInfo = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        const auto& accumulateSpirv     = decompressShaderCached(auto_hdr_accumulate_comp);
        smInfo.codeSize                 = accumulateSpirv.size() * sizeof(uint32_t);
        smInfo.pCode                    = accumulateSpirv.data();
        pLogicalDevice->vkd.CreateShaderModule(pLogicalDevice->device, &smInfo, nullptr, &m_accumulateModule);

        const auto& reduceSpirv = decompressShaderCached(auto_hdr_reduce_comp);
        smInfo.codeSize         = reduceSpirv.size() * sizeof(uint32_t);
        smInfo.pCode            = reduceSpirv.data();
        pLogicalDevice->vkd.CreateShaderModule(pLogicalDevice->device, &smInfo, nullptr, &m_reduceModule);

        // 9. Pipeline Layouts & Pipelines
        VkPipelineLayoutCreateInfo accPlInfo = {
            .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext                  = nullptr,
            .flags                  = 0,
            .setLayoutCount         = 1,
            .pSetLayouts            = &m_accumulateSetLayout,
            .pushConstantRangeCount = 0,
            .pPushConstantRanges    = nullptr};
        pLogicalDevice->vkd.CreatePipelineLayout(pLogicalDevice->device, &accPlInfo, nullptr, &m_accumulateLayout);

        VkComputePipelineCreateInfo accCpInfo = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        accCpInfo.stage                       = {
            .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext               = nullptr,
            .flags               = 0,
            .stage               = VK_SHADER_STAGE_COMPUTE_BIT,
            .module              = m_accumulateModule,
            .pName               = "main",
            .pSpecializationInfo = nullptr};
        accCpInfo.stage.pSpecializationInfo = &m_accSpecInfo;
        accCpInfo.layout                    = m_accumulateLayout;
        pLogicalDevice->vkd.CreateComputePipelines(
            pLogicalDevice->device, pLogicalDevice->pipelineCache, 1, &accCpInfo, nullptr, &m_accumulatePipeline);

        VkPipelineLayoutCreateInfo redPlInfo = {
            .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext                  = nullptr,
            .flags                  = 0,
            .setLayoutCount         = 1,
            .pSetLayouts            = &m_reduceSetLayout,
            .pushConstantRangeCount = 0,
            .pPushConstantRanges    = nullptr};
        pLogicalDevice->vkd.CreatePipelineLayout(pLogicalDevice->device, &redPlInfo, nullptr, &m_reduceLayout);

        VkComputePipelineCreateInfo redCpInfo = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        redCpInfo.stage                       = {
            .sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext               = nullptr,
            .flags               = 0,
            .stage               = VK_SHADER_STAGE_COMPUTE_BIT,
            .module              = m_reduceModule,
            .pName               = "main",
            .pSpecializationInfo = nullptr};
        redCpInfo.stage.pSpecializationInfo = &m_redSpecInfo;
        redCpInfo.layout                    = m_reduceLayout;
        pLogicalDevice->vkd.CreateComputePipelines(
            pLogicalDevice->device, pLogicalDevice->pipelineCache, 1, &redCpInfo, nullptr, &m_reducePipeline);

        Logger::debug("AutoHdrAnalyzer initialized");
    }

    void AutoHdrAnalyzer::readTuning(Config* pConfig)
    {
        const bool nativeHdr = m_redSpecData.sdrSource == 0;
        const auto read      = [pConfig](const char* key, const AdaptiveRange& range, float defaultVal) {
            return std::clamp(pConfig->getOption<float>(key, defaultVal), range.minVal, range.maxVal);
        };
        m_tuning = {
            .adaptationSpeed =
                read("hdrAdaptiveSpeed", kAdaptiveSpeed, nativeHdr ? kNativeHdrSpeed : kAdaptiveSpeed.defaultVal),
            .targetWhite  = resolveWhiteNits(pConfig, nativeHdr) * 0.01f,
            .peakScale    = read("hdrAdaptivePeakScale", kAdaptivePeakScale, kAdaptivePeakScale.defaultVal),
            .midtoneRange = read(
                "hdrAdaptiveMidtoneRange", kAdaptiveMidtoneRange,
                nativeHdr ? kNativeHdrMidtoneRange : kAdaptiveMidtoneRange.defaultVal),
            .highlightStrength = readHighlightStrength(pConfig),
            .eyeAdaptation     = readEyeAdaptation(pConfig, nativeHdr),
            .eyeSeconds        = read("hdrEyeAdaptationTime", kEyeSeconds, kEyeSeconds.defaultVal),
            .eyeBrightSeconds  = read("hdrEyeAdaptationBrightTime", kEyeBrightSeconds, kEyeBrightSeconds.defaultVal)};
    }

    float AutoHdrAnalyzer::readHighlightStrength(Config* pConfig)
    {
        return std::clamp(
            pConfig->getOption<float>("hdrHighlightStrength", kHighlightStrength.defaultVal), kHighlightStrength.minVal,
            kHighlightStrength.maxVal);
    }

    float AutoHdrAnalyzer::nativeEyeAdaptationDefault(Config* pConfig)
    {
        return pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough") == "passthrough" ? 1.0f : 0.0f;
    }

    float AutoHdrAnalyzer::readEyeAdaptation(Config* pConfig, bool nativeHdr)
    {
        float value = 0.0f;
        if (!nativeHdr) {
            value = pConfig->getOption<float>("hdrEyeAdaptation", kEyeAdaptation.defaultVal);
        } else {
            const auto mode = pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
            if (mode == "off" || (mode == "manual" && g_manualCalibrationPaused.load())) return 0.0f;
            value = pConfig->getOption<float>("hdrEyeAdaptationNative", nativeEyeAdaptationDefault(pConfig));
        }
        return std::clamp(value, kEyeAdaptation.minVal, kEyeAdaptation.maxVal);
    }

    float AutoHdrAnalyzer::eyeExposure(float eyeStops, bool nativeHdr)
    {
        const float outside = std::max(std::abs(eyeStops) - (nativeHdr ? 1.0f : 0.5f), 0.0f);
        if (eyeStops < 0.0f) return std::min(outside * 0.5f, nativeHdr ? 1.0f : 2.0f);
        return -std::min(outside * 0.65f, nativeHdr ? 1.0f : 1.25f);
    }

    bool AutoHdrAnalyzer::readHighlightClip(Config* pConfig)
    {
        return pConfig->getOption<std::string>("hdrHighlightRollOff", "rolloff") == "clip";
    }

    void AutoHdrAnalyzer::readbackMetrics(uint32_t imageIndex)
    {
        if (!m_mappedMetrics || imageIndex >= m_imageCount) return;
        const auto* slot = reinterpret_cast<const float*>(
            static_cast<const uint8_t*>(m_mappedMetrics) + imageIndex * kMetricsSlotSize);
        // A slot stays zero until its image's first submission completes; keep the previous values meanwhile
        // instead of feeding zeros to the HDR metadata.
        if (slot[0] == 0.0f && slot[1] == 0.0f) return;
        std::memcpy(m_metrics.data(), slot, sizeof(m_metrics));
    }

    void AutoHdrAnalyzer::updateFrameSlot(uint32_t imageIndex)
    {
        if (!m_mappedFrameSlots || imageIndex >= m_imageCount) return;
        const auto now         = std::chrono::steady_clock::now();
        const float frameTime  = std::chrono::duration<float>(now - m_lastFrame).count();
        const float sinceScene = std::chrono::duration<float>(now - m_lastMeasurement).count();
        m_lastFrame            = now;

        // Measuring every second frame is enough for a smoothed average. Slow games measure every frame, where the longer
        // gap would show as brightness steps.
        constexpr float kSlowFrame = 1.0f / 35.0f;
        const bool measure         = !m_measuredLastFrame || frameTime > kSlowFrame;
        m_measuredLastFrame        = measure;

        FrameSlot slot = {};
        if (measure) {
            m_lastMeasurement = now;
            slot.accumulate   = m_accumulateGroups;
            slot.reduce       = {.x = 1, .y = 1, .z = 1};
            // The cap keeps a loading screen or a paused game from turning into one visible brightness jump.
            // The first call is measured from the clock's epoch, so it lands on the cap as well.
            slot.deltaTime = std::clamp(sinceScene, 0.0f, 0.1f);
            slot.tuning    = m_tuning;
        }
        std::memcpy(static_cast<uint8_t*>(m_mappedFrameSlots) + imageIndex * m_frameSlotStride, &slot, sizeof(slot));
    }

    HdrStatus AutoHdrAnalyzer::status() const
    {
        HdrStatus s;
        s.measured          = true;
        s.nativeHdr         = m_redSpecData.sdrSource == 0;
        s.passthrough       = m_redSpecData.calibrationMode == 1;
        s.whitePoint        = m_tuning.targetWhite * 100.0f;
        s.peak              = m_redSpecData.targetPeak * 100.0f;
        s.highlightStrength = m_tuning.highlightStrength;
        s.peakStability     = m_tuning.peakScale;
        s.midtoneRange      = m_tuning.midtoneRange;
        s.eyeAdaptation     = m_tuning.eyeAdaptation;
        // Same check as in readbackMetrics
        s.ready = m_metrics[TargetWhite] != 0.0f || m_metrics[TargetPeak] != 0.0f;
        if (!s.ready) return s;

        s.average              = m_metrics[MeasuredAverage] * 100.0f;
        s.p99                  = m_metrics[MeasuredP99] * 100.0f;
        s.metadataPeak         = m_metrics[TargetPeak] * 100.0f;
        s.metadataFrameAverage = m_metrics[TargetWhite] * 100.0f;
        s.eyeStops             = m_metrics[EyeStops];
        s.eyeExposure          = s.eyeAdaptation * eyeExposure(s.eyeStops, s.nativeHdr);
        if (s.passthrough) return s; // the white and highlight metrics hold measurements or nothing there

        // Same formulas as in auto_hdr_reduce.comp.glsl
        constexpr float kMidGrey      = 0.18f;
        constexpr float kMaxReduction = 0.75f;
        s.stops                       = std::log2(std::max(s.average / s.whitePoint, 1e-5f) / kMidGrey);
        s.white                       = m_metrics[TargetWhite] * 100.0f;
        if (!s.nativeHdr) {
            s.usedStops          = s.stops + (s.eyeStops - s.stops) * s.eyeAdaptation;
            const float t        = std::clamp(s.usedStops * 0.5f, 0.0f, 1.0f);
            s.possibleReduction  = kMaxReduction * t * t * (3.0f - 2.0f * t);
            s.highlightReduction = 1.0f - m_metrics[SceneExpansion];
            s.highlights         = m_metrics[HighlightGain] * 100.0f;
        }
        return s;
    }

    bool AutoHdrAnalyzer::getUpdatedMetadata(float& outPeak, float& outWhite)
    {
        if (!m_mappedMetrics) return false;
        // Shader stores nits * 0.01f, multiply by 100 to get actual nits
        float peak  = m_metrics[TargetPeak] * 100.0f;
        float white = m_metrics[TargetWhite] * 100.0f;

        // Every update is compositor protocol traffic, and a fade moves the values a little each frame. Skip changes nobody
        // can see: below 2 % of the last sent value, and never less than 1 nit.
        const auto changed = [](float value, float last) {
            return std::abs(value - last) > std::max(1.0f, last * 0.02f);
        };
        if (changed(peak, m_lastPeak) || changed(white, m_lastWhite)) {
            outPeak     = peak;
            outWhite    = white;
            m_lastPeak  = peak;
            m_lastWhite = white;
            return true;
        }
        return false;
    }

    AutoHdrAnalyzer::~AutoHdrAnalyzer()
    {
        if (!pLogicalDevice) return;
        pLogicalDevice->vkd.DestroyPipeline(pLogicalDevice->device, m_accumulatePipeline, nullptr);
        pLogicalDevice->vkd.DestroyPipeline(pLogicalDevice->device, m_reducePipeline, nullptr);
        pLogicalDevice->vkd.DestroyPipelineLayout(pLogicalDevice->device, m_accumulateLayout, nullptr);
        pLogicalDevice->vkd.DestroyPipelineLayout(pLogicalDevice->device, m_reduceLayout, nullptr);
        pLogicalDevice->vkd.DestroyShaderModule(pLogicalDevice->device, m_accumulateModule, nullptr);
        pLogicalDevice->vkd.DestroyShaderModule(pLogicalDevice->device, m_reduceModule, nullptr);
        pLogicalDevice->vkd.DestroyDescriptorPool(pLogicalDevice->device, m_descriptorPool, nullptr);
        pLogicalDevice->vkd.DestroyDescriptorSetLayout(pLogicalDevice->device, m_accumulateSetLayout, nullptr);
        pLogicalDevice->vkd.DestroyDescriptorSetLayout(pLogicalDevice->device, m_reduceSetLayout, nullptr);
        pLogicalDevice->vkd.DestroyDescriptorSetLayout(pLogicalDevice->device, m_metricsSetLayout, nullptr);
        pLogicalDevice->vkd.DestroySampler(pLogicalDevice->device, m_sampler, nullptr);
        if (m_histogramBuffer) pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, m_histogramBuffer, nullptr);
        if (m_temporalBuffer) pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, m_temporalBuffer, nullptr);
        if (m_mappedMetrics) pLogicalDevice->vkd.UnmapMemory(pLogicalDevice->device, m_stagingMetricsMemory);
        if (m_stagingMetricsBuffer)
            pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, m_stagingMetricsBuffer, nullptr);
        if (m_stagingMetricsMemory)
            pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_stagingMetricsMemory, nullptr);
        if (m_mappedFrameSlots) pLogicalDevice->vkd.UnmapMemory(pLogicalDevice->device, m_frameSlotMemory);
        if (m_frameSlotBuffer) pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, m_frameSlotBuffer, nullptr);
        if (m_frameSlotMemory) pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_frameSlotMemory, nullptr);
        if (m_metricsBuffer) pLogicalDevice->vkd.DestroyBuffer(pLogicalDevice->device, m_metricsBuffer, nullptr);
        if (m_histogramMemory) pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_histogramMemory, nullptr);
        if (m_temporalMemory) pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_temporalMemory, nullptr);
        if (m_metricsMemory) pLogicalDevice->vkd.FreeMemory(pLogicalDevice->device, m_metricsMemory, nullptr);
    }

    void AutoHdrAnalyzer::updateInputViews(const std::vector<VkImageView>& inputImageViews)
    {
        for (uint32_t i = 0; i < m_imageCount; i++) {
            if (i >= inputImageViews.size() || inputImageViews[i] == VK_NULL_HANDLE) continue;

            VkDescriptorImageInfo imgInfo = {
                .sampler     = m_sampler,
                .imageView   = inputImageViews[i],
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet accWrite = {
                .sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext            = nullptr,
                .dstSet           = m_accumulateSets[i],
                .dstBinding       = 0,
                .dstArrayElement  = 0,
                .descriptorCount  = 1,
                .descriptorType   = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo       = &imgInfo,
                .pBufferInfo      = nullptr,
                .pTexelBufferView = nullptr};
            pLogicalDevice->vkd.UpdateDescriptorSets(pLogicalDevice->device, 1, &accWrite, 0, nullptr);
        }
    }

    void AutoHdrAnalyzer::recordCommands(VkCommandBuffer cmdBuf, VkImageView /*inputImageView*/, uint32_t imageIndex)
    {
        // The histogram, the temporal state and the metrics are shared by every swapchain image: the clear and the reduce pass
        // must wait for the previous frame's accesses and see its results (SYNC-HAZARD-WRITE-AFTER-WRITE between submits
        // otherwise).
        const VkMemoryBarrier reuseBarrier = {
            .sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        pLogicalDevice->vkd.CmdPipelineBarrier(
            cmdBuf,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, // the previous frame's HDR output reads the metrics
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &reuseBarrier, 0, nullptr, 0,
            nullptr);
        pLogicalDevice->vkd.CmdFillBuffer(cmdBuf, m_histogramBuffer, 0, VK_WHOLE_SIZE, 0);

        VkBufferMemoryBarrier histBarrier = {};
        histBarrier.sType                 = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        histBarrier.srcAccessMask         = VK_ACCESS_TRANSFER_WRITE_BIT;
        histBarrier.dstAccessMask         = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        histBarrier.srcQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
        histBarrier.dstQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
        histBarrier.buffer                = m_histogramBuffer;
        histBarrier.offset                = 0;
        histBarrier.size                  = VK_WHOLE_SIZE;
        pLogicalDevice->vkd.CmdPipelineBarrier(
            cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1,
            &histBarrier, 0, nullptr);

        // Accumulate Pass
        pLogicalDevice->vkd.CmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_accumulatePipeline);
        pLogicalDevice->vkd.CmdBindDescriptorSets(
            cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_accumulateLayout, 0, 1, &m_accumulateSets[imageIndex], 0,
            nullptr);

        const VkDeviceSize slotOffset = imageIndex * m_frameSlotStride;
        pLogicalDevice->vkd.CmdDispatchIndirect(
            cmdBuf, m_frameSlotBuffer, slotOffset + offsetof(FrameSlot, accumulate));

        VkBufferMemoryBarrier accToRedBarrier = {};
        accToRedBarrier.sType                 = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        accToRedBarrier.srcAccessMask         = VK_ACCESS_SHADER_WRITE_BIT;
        accToRedBarrier.dstAccessMask         = VK_ACCESS_SHADER_READ_BIT;
        accToRedBarrier.srcQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
        accToRedBarrier.dstQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
        accToRedBarrier.buffer                = m_histogramBuffer;
        accToRedBarrier.offset                = 0;
        accToRedBarrier.size                  = VK_WHOLE_SIZE;
        pLogicalDevice->vkd.CmdPipelineBarrier(
            cmdBuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1,
            &accToRedBarrier, 0, nullptr);

        // Reduce Pass
        pLogicalDevice->vkd.CmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_reducePipeline);
        pLogicalDevice->vkd.CmdBindDescriptorSets(
            cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_reduceLayout, 0, 1, &m_reduceSets[imageIndex], 0, nullptr);
        pLogicalDevice->vkd.CmdDispatchIndirect(cmdBuf, m_frameSlotBuffer, slotOffset + offsetof(FrameSlot, reduce));

        // Copy metrics to staging buffer for CPU readback (dynamic HDR metadata)
        // The second barrier orders this copy after the previous one into the same slot. With mailbox presentation an image
        // can come back before that submission is synchronized (SYNC-HAZARD-WRITE-AFTER-WRITE otherwise).
        const VkBufferMemoryBarrier copyBarriers[] = {
            {.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
             .srcAccessMask       = VK_ACCESS_SHADER_WRITE_BIT,
             .dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT,
             .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
             .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
             .buffer              = m_metricsBuffer,
             .offset              = 0,
             .size                = kMetricsSlotSize},
            {.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
             .srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
             .dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
             .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
             .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
             .buffer              = m_stagingMetricsBuffer,
             .offset              = imageIndex * kMetricsSlotSize,
             .size                = kMetricsSlotSize}};
        pLogicalDevice->vkd.CmdPipelineBarrier(
            cmdBuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 2, copyBarriers, 0, nullptr);

        VkBufferCopy copyRegion = {.srcOffset = 0, .dstOffset = imageIndex * kMetricsSlotSize, .size = kMetricsSlotSize};
        pLogicalDevice->vkd.CmdCopyBuffer(cmdBuf, m_metricsBuffer, m_stagingMetricsBuffer, 1, &copyRegion);
    }
} // namespace vkBasalt
