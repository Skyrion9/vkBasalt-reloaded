#include "frame_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>

#include "buffer.hpp"
#include "image.hpp"
#include "image_view.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "logical_device.hpp"
#include "pq.hpp"
#include "shader_sources.hpp"

namespace vkBasalt
{
    namespace
    {
        // PQ codes of colors lie close together, and the colors of an SDR game close to the middle of BT.2020
        constexpr float kHdrChromaZoom = 2.0f;

        bool isSdr(ColorSpaceMode mode)
        {
            return mode == ColorSpaceMode::SDR_SRGB || mode == ColorSpaceMode::DISPLAY_P3_NONLINEAR;
        }

        // Room above the display's peak, so that levels it can't show are visible as such
        float axisTop(const FrameAnalyzer::Info& info)
        {
            if (isSdr(info.output.mode)) return 0.0f;
            const float needed = std::max(info.peakNits, isSdr(info.game.mode) ? 1000.0f : 4000.0f);
            for (const float top : {1000.0f, 2000.0f, 4000.0f})
                if (needed <= top) return top;
            return 10000.0f;
        }

        void memoryBarrier(
            LogicalDevice* pDevice,
            VkCommandBuffer commandBuffer,
            VkPipelineStageFlags srcStage,
            VkAccessFlags srcAccess,
            VkPipelineStageFlags dstStage,
            VkAccessFlags dstAccess)
        {
            const VkMemoryBarrier barrier = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = srcAccess, .dstAccessMask = dstAccess};
            pDevice->vkd.CmdPipelineBarrier(commandBuffer, srcStage, dstStage, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }
    } // namespace

    float FrameAnalyzer::Axis::position(float level) const
    {
        if (isHdr()) return std::min(linearToPq(level / 100.0f) / linearToPq(topNits / 100.0f), 1.0f);
        const float c = std::clamp(level / 100.0f, 0.0f, 1.0f);
        return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    }

    float FrameAnalyzer::Axis::level(float position) const
    {
        if (isHdr()) return pqToLinear(position * linearToPq(topNits / 100.0f)) * 100.0f;
        return 100.0f * (position <= 0.04045f ? position / 12.92f : std::pow((position + 0.055f) / 1.055f, 2.4f));
    }

    std::array<float, 2> FrameAnalyzer::Axis::chroma(float r, float g, float b) const
    {
        // Same as in frame_accumulate.comp.glsl
        float lumaR = 0.2126f, lumaB = 0.0722f, zoom = 1.0f, white = 100.0f;
        if (isHdr()) {
            const float r709 = r, g709 = g, b709 = b;
            r     = 0.6274f * r709 + 0.3293f * g709 + 0.0433f * b709;
            g     = 0.0691f * r709 + 0.9195f * g709 + 0.0114f * b709;
            b     = 0.0164f * r709 + 0.0880f * g709 + 0.8956f * b709;
            lumaR = 0.2627f;
            lumaB = 0.0593f;
            zoom  = kHdrChromaZoom;
            white = whiteNits;
        }
        r                = position(r * white);
        g                = position(g * white);
        b                = position(b * white);
        const float luma = lumaR * r + (1.0f - lumaR - lumaB) * g + lumaB * b;
        return {
            std::clamp(0.5f + (b - luma) / (2.0f * (1.0f - lumaB)) * zoom, 0.0f, 1.0f),
            std::clamp(0.5f - (r - luma) / (2.0f * (1.0f - lumaR)) * zoom, 0.0f, 1.0f)};
    }

    FrameAnalyzer::Levels FrameAnalyzer::levels() const
    {
        Levels result;
        if (!m_mappedLevels) return result;
        // Another frame may be writing it. The result is then off for one frame, which nobody can see.
        std::array<uint32_t, kLevelBins> counts;
        std::copy_n(m_mappedLevels, kLevelBins, counts.begin());
        double total = 0.0, sum = 0.0;
        for (uint32_t i = 0; i < kLevelBins; i++) {
            total += counts[i];
            sum += static_cast<double>(counts[i]) * m_axis.level(static_cast<float>(i) / (kLevelBins - 1));
        }
        if (total <= 0.0) return result;

        result.ready     = true;
        result.average   = static_cast<float>(sum / total);
        double above     = 0.0;
        bool haveHighest = false;
        for (uint32_t i = kLevelBins; i-- > 0;) {
            above += counts[i];
            const float level = m_axis.level(static_cast<float>(i) / (kLevelBins - 1));
            if (!haveHighest && above >= total * 0.0001) {
                result.highest = level;
                haveHighest    = true;
            }
            if (above >= total * 0.01) {
                result.bright = level;
                break;
            }
        }
        return result;
    }

    FrameAnalyzer::FrameAnalyzer(const Info& info) :
        m_pDevice(info.pLogicalDevice), m_extent(info.extent), m_codeNits(info.codeNits),
        m_axis{.topNits = axisTop(info), .whiteNits = info.whiteNits, .peakNits = info.peakNits}
    {
        m_sources[ScopeSourceOutput].image = info.output;
        m_sources[ScopeSourceGame].image   = info.game;

        createBuffers();
        createScopeImages();
        createLayouts();
        createSource(ScopeSourceOutput);
        createSource(ScopeSourceGame);
        createResolveSet();
        updateControl();
        Logger::debug("FrameAnalyzer resources created");
    }

    void FrameAnalyzer::updateControl()
    {
        if (!m_mappedControl) return;
        const int source = g_scopeSource.load() == ScopeSourceGame ? ScopeSourceGame : ScopeSourceOutput;
        *m_mappedControl = (m_enabled && m_overlayVisible) ? static_cast<uint32_t>(source) + 1u : 0u;
    }

    void FrameAnalyzer::createBuffers()
    {
        constexpr VkBufferUsageFlags kUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        m_histBuffer =
            createDeviceLocalBuffer(m_pDevice, HIST_SIZE, kUsage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, m_histMemory);
        m_waveBuffer = createDeviceLocalBuffer(m_pDevice, SCOPE_SIZE, kUsage, m_waveMemory);
        m_vecBuffer  = createDeviceLocalBuffer(m_pDevice, SCOPE_SIZE, kUsage, m_vecMemory);

        const auto createMapped = [&](VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer,
                                      VkDeviceMemory& memory) {
            createBuffer(
                m_pDevice, size, usage, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                buffer, memory);
            void* mapped = nullptr;
            if (m_pDevice->vkd.MapMemory(m_pDevice->device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
                return static_cast<uint32_t*>(nullptr);
            std::fill_n(static_cast<uint32_t*>(mapped), size / sizeof(uint32_t), 0u);
            return static_cast<uint32_t*>(mapped);
        };
        m_mappedControl = createMapped(16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, m_controlBuffer, m_controlMemory);
        m_mappedLevels  = createMapped(
            kLevelBins * sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, m_levelsBuffer, m_levelsMemory);
    }

    void FrameAnalyzer::createScopeImages()
    {
        for (int i = 0; i < SCOPE_COUNT; i++) {
            m_scopeImages[i] = createDeviceLocalImage(
                m_pDevice, SCOPE_DIM, SCOPE_DIM, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, m_scopeMemory[i]);
            m_scopeViews[i] = createImageView(m_pDevice, m_scopeImages[i], VK_FORMAT_R8G8B8A8_UNORM);
        }
        const VkSamplerCreateInfo samplerInfo = {
            .sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter    = VK_FILTER_LINEAR,
            .minFilter    = VK_FILTER_LINEAR,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        m_pDevice->vkd.CreateSampler(m_pDevice->device, &samplerInfo, nullptr, &m_sampler);
    }

    void FrameAnalyzer::createLayouts()
    {
        const auto& vkd = m_pDevice->vkd;
        VkDevice device = m_pDevice->device;

        const auto createLayout = [&](const std::vector<VkDescriptorType>& types, VkDescriptorSetLayout& setLayout,
                                      VkPipelineLayout& pipelineLayout) {
            std::vector<VkDescriptorSetLayoutBinding> bindings;
            for (uint32_t i = 0; i < types.size(); i++)
                bindings.push_back(
                    {.binding         = i,
                     .descriptorType  = types[i],
                     .descriptorCount = 1,
                     .stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT});
            const VkDescriptorSetLayoutCreateInfo setInfo = {
                .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = static_cast<uint32_t>(bindings.size()),
                .pBindings    = bindings.data()};
            vkd.CreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout);
            const VkPipelineLayoutCreateInfo layoutInfo = {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &setLayout};
            vkd.CreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout);
        };
        constexpr VkDescriptorType kSampler = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr VkDescriptorType kBuffer  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        constexpr VkDescriptorType kImage   = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        createLayout({kSampler, kBuffer, kBuffer, kBuffer, kBuffer}, m_accumDSL, m_accumLayout);
        createLayout({kBuffer, kBuffer, kBuffer, kImage, kImage, kImage, kBuffer}, m_resolveDSL, m_resolveLayout);

        const auto createModule = [&](const std::vector<uint32_t>& code, VkShaderModule& module) {
            const VkShaderModuleCreateInfo info = {
                .sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                .codeSize = code.size() * sizeof(uint32_t),
                .pCode    = code.data()};
            vkd.CreateShaderModule(device, &info, nullptr, &module);
        };
        createModule(decompressShaderCached(frame_accumulate_comp), m_accumShader);
        createModule(decompressShaderCached(frame_resolve_comp), m_resolveShader);

        const auto setsPerSource = static_cast<uint32_t>(m_sources[ScopeSourceOutput].image.images.size());
        const auto accumSets = setsPerSource + static_cast<uint32_t>(m_sources[ScopeSourceGame].image.images.size());
        const VkDescriptorPoolSize poolSizes[] = {
            {.type = kSampler, .descriptorCount = accumSets},
            {.type = kBuffer, .descriptorCount = accumSets * 4 + 4},
            {.type = kImage, .descriptorCount = SCOPE_COUNT}};
        const VkDescriptorPoolCreateInfo poolInfo = {
            .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets       = accumSets + 1,
            .poolSizeCount = static_cast<uint32_t>(std::size(poolSizes)),
            .pPoolSizes    = poolSizes};
        vkd.CreateDescriptorPool(device, &poolInfo, nullptr, &m_pool);
    }

    VkPipeline FrameAnalyzer::createPipeline(VkShaderModule module, VkPipelineLayout layout, const SpecData& spec)
    {
        const VkSpecializationMapEntry entries[] = {
            {.constantID = 0, .offset = offsetof(SpecData, width), .size = sizeof(uint32_t)},
            {.constantID = 1, .offset = offsetof(SpecData, height), .size = sizeof(uint32_t)},
            {.constantID = 2, .offset = offsetof(SpecData, hardwareDecoded), .size = sizeof(int32_t)},
            {.constantID = 3, .offset = offsetof(SpecData, passSource), .size = sizeof(uint32_t)},
            {.constantID = 4, .offset = offsetof(SpecData, whiteNits), .size = sizeof(float)},
            {.constantID = 5, .offset = offsetof(SpecData, topNits), .size = sizeof(float)},
            {.constantID = 6, .offset = offsetof(SpecData, codeNits), .size = sizeof(float)},
            {.constantID = 7, .offset = offsetof(SpecData, chromaZoom), .size = sizeof(float)},
            {.constantID = 65535, .offset = offsetof(SpecData, colorSpaceMode), .size = sizeof(int32_t)}};
        const VkSpecializationInfo specInfo = {
            .mapEntryCount = static_cast<uint32_t>(std::size(entries)),
            .pMapEntries   = entries,
            .dataSize      = sizeof(spec),
            .pData         = &spec};
        const VkComputePipelineCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage =
                {.sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage               = VK_SHADER_STAGE_COMPUTE_BIT,
                 .module              = module,
                 .pName               = "main",
                 .pSpecializationInfo = &specInfo},
            .layout = layout};
        VkPipeline pipeline = VK_NULL_HANDLE;
        m_pDevice->vkd.CreateComputePipelines(
            m_pDevice->device, m_pDevice->pipelineCache, 1, &info, nullptr, &pipeline);
        return pipeline;
    }

    void FrameAnalyzer::createSource(ScopeSource index)
    {
        Source& source = m_sources[index];
        // The image's own format is always allowed for a view, other ones are not. An _SRGB view decodes by itself.
        // Sampled only: the images may have storage usage, which _SRGB formats don't support.
        for (VkImage image : source.image.images)
            source.views.push_back(createImageView(
                m_pDevice, image, source.image.format, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_USAGE_SAMPLED_BIT));

        source.pipeline = createPipeline(
            m_accumShader, m_accumLayout,
            {.width           = m_extent.width,
             .height          = m_extent.height,
             .hardwareDecoded = isSRGB(source.image.format) ? 1 : 0,
             .passSource      = static_cast<uint32_t>(index) + 1u,
             .whiteNits       = m_axis.whiteNits,
             .topNits         = m_axis.topNits,
             .codeNits        = m_codeNits,
             .chromaZoom      = m_axis.isHdr() ? kHdrChromaZoom : 1.0f,
             .colorSpaceMode  = static_cast<int32_t>(source.image.mode)});

        const auto count = static_cast<uint32_t>(source.image.images.size());
        const std::vector<VkDescriptorSetLayout> layouts(count, m_accumDSL);
        const VkDescriptorSetAllocateInfo allocInfo = {
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool     = m_pool,
            .descriptorSetCount = count,
            .pSetLayouts        = layouts.data()};
        source.sets.resize(count);
        m_pDevice->vkd.AllocateDescriptorSets(m_pDevice->device, &allocInfo, source.sets.data());

        const VkDescriptorBufferInfo buffers[] = {
            {.buffer = m_histBuffer, .range = VK_WHOLE_SIZE},
            {.buffer = m_waveBuffer, .range = VK_WHOLE_SIZE},
            {.buffer = m_vecBuffer, .range = VK_WHOLE_SIZE},
            {.buffer = m_controlBuffer, .range = VK_WHOLE_SIZE}};
        for (uint32_t i = 0; i < count; i++) {
            const VkDescriptorImageInfo image = {
                .sampler     = m_sampler,
                .imageView   = source.views[i],
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            const VkWriteDescriptorSet writes[] = {
                {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                 .dstSet          = source.sets[i],
                 .dstBinding      = 0,
                 .descriptorCount = 1,
                 .descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                 .pImageInfo      = &image},
                {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                 .dstSet          = source.sets[i],
                 .dstBinding      = 1,
                 .descriptorCount = static_cast<uint32_t>(std::size(buffers)),
                 .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                 .pBufferInfo     = buffers}};
            m_pDevice->vkd.UpdateDescriptorSets(
                m_pDevice->device, static_cast<uint32_t>(std::size(writes)), writes, 0, nullptr);
        }
    }

    void FrameAnalyzer::createResolveSet()
    {
        m_resolvePipeline =
            createPipeline(m_resolveShader, m_resolveLayout, {.width = m_extent.width, .height = m_extent.height});

        const VkDescriptorSetAllocateInfo allocInfo = {
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool     = m_pool,
            .descriptorSetCount = 1,
            .pSetLayouts        = &m_resolveDSL};
        m_pDevice->vkd.AllocateDescriptorSets(m_pDevice->device, &allocInfo, &m_resolveSet);

        const VkDescriptorBufferInfo buffers[] = {
            {.buffer = m_histBuffer, .range = VK_WHOLE_SIZE},
            {.buffer = m_waveBuffer, .range = VK_WHOLE_SIZE},
            {.buffer = m_vecBuffer, .range = VK_WHOLE_SIZE}};
        const VkDescriptorBufferInfo control = {.buffer = m_controlBuffer, .range = VK_WHOLE_SIZE};
        std::array<VkDescriptorImageInfo, SCOPE_COUNT> images{};
        for (int i = 0; i < SCOPE_COUNT; i++)
            images[i] = {.imageView = m_scopeViews[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        const VkWriteDescriptorSet writes[] = {
            {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
             .dstSet          = m_resolveSet,
             .dstBinding      = 0,
             .descriptorCount = static_cast<uint32_t>(std::size(buffers)),
             .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
             .pBufferInfo     = buffers},
            {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
             .dstSet          = m_resolveSet,
             .dstBinding      = 3,
             .descriptorCount = SCOPE_COUNT,
             .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
             .pImageInfo      = images.data()},
            {.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
             .dstSet          = m_resolveSet,
             .dstBinding      = 6,
             .descriptorCount = 1,
             .descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
             .pBufferInfo     = &control}};
        m_pDevice->vkd.UpdateDescriptorSets(
            m_pDevice->device, static_cast<uint32_t>(std::size(writes)), writes, 0, nullptr);
    }

    // The dispatches are always recorded, command buffers are reused for many frames. The shaders return at once when the
    // control buffer says that their image is not shown.
    void FrameAnalyzer::recordAccumulate(VkCommandBuffer commandBuffer, const Source& source, uint32_t imageIndex)
    {
        if (imageIndex >= source.sets.size()) return;
        const auto& vkd = m_pDevice->vkd;
        vkd.CmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, source.pipeline);
        vkd.CmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_accumLayout, 0, 1, &source.sets[imageIndex], 0, nullptr);
        vkd.CmdDispatch(commandBuffer, (m_extent.width + 15) / 16, (m_extent.height + 15) / 16, 1);
    }

    void FrameAnalyzer::recordBeforeEffects(VkCommandBuffer commandBuffer, uint32_t imageIndex)
    {
        // The buffers are shared by all frames, so clearing waits for the previous frame's use of them
        memoryBarrier(
            m_pDevice, commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT);
        for (VkBuffer buffer : {m_histBuffer, m_waveBuffer, m_vecBuffer})
            m_pDevice->vkd.CmdFillBuffer(commandBuffer, buffer, 0, VK_WHOLE_SIZE, 0);
        memoryBarrier(
            m_pDevice, commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        recordAccumulate(commandBuffer, m_sources[ScopeSourceGame], imageIndex);
    }

    void FrameAnalyzer::recordCommands(VkCommandBuffer commandBuffer, uint32_t imageIndex)
    {
        const auto& vkd = m_pDevice->vkd;
        memoryBarrier(
            m_pDevice, commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        recordAccumulate(commandBuffer, m_sources[ScopeSourceOutput], imageIndex);
        memoryBarrier(
            m_pDevice, commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);

        // The old content is replaced completely, so it can be discarded. All frames share the images, so this waits for the
        // previous frame's resolve pass and for the overlay that shows them.
        std::array<VkImageMemoryBarrier, SCOPE_COUNT> barriers{};
        for (int i = 0; i < SCOPE_COUNT; i++)
            barriers[i] = {
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask       = VK_ACCESS_SHADER_WRITE_BIT,
                .dstAccessMask       = VK_ACCESS_SHADER_WRITE_BIT,
                .oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout           = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = m_scopeImages[i],
                .subresourceRange    = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
        vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, SCOPE_COUNT, barriers.data());

        vkd.CmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_resolvePipeline);
        vkd.CmdBindDescriptorSets(
            commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_resolveLayout, 0, 1, &m_resolveSet, 0, nullptr);
        vkd.CmdDispatch(commandBuffer, (SCOPE_DIM + 15) / 16, (SCOPE_DIM + 15) / 16, 1);

        for (VkImageMemoryBarrier& barrier : barriers) {
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barrier.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
        }
        vkd.CmdPipelineBarrier(
            commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
            0, nullptr, SCOPE_COUNT, barriers.data());

        // Luminance is the last quarter of the histogram buffer
        constexpr VkDeviceSize kSize = kLevelBins * sizeof(uint32_t);
        const VkBufferCopy region    = {.srcOffset = 3 * kSize, .dstOffset = 0, .size = kSize};
        vkd.CmdCopyBuffer(commandBuffer, m_histBuffer, m_levelsBuffer, 1, &region);
        memoryBarrier(
            m_pDevice, commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    }

    FrameAnalyzer::~FrameAnalyzer()
    {
        const auto& vkd = m_pDevice->vkd;
        VkDevice device = m_pDevice->device;

        vkd.DestroyDescriptorPool(device, m_pool, nullptr);
        vkd.DestroySampler(device, m_sampler, nullptr);
        for (const Source& source : m_sources) {
            vkd.DestroyPipeline(device, source.pipeline, nullptr);
            for (VkImageView view : source.views)
                vkd.DestroyImageView(device, view, nullptr);
        }
        vkd.DestroyPipeline(device, m_resolvePipeline, nullptr);
        vkd.DestroyPipelineLayout(device, m_accumLayout, nullptr);
        vkd.DestroyPipelineLayout(device, m_resolveLayout, nullptr);
        vkd.DestroyDescriptorSetLayout(device, m_accumDSL, nullptr);
        vkd.DestroyDescriptorSetLayout(device, m_resolveDSL, nullptr);
        vkd.DestroyShaderModule(device, m_accumShader, nullptr);
        vkd.DestroyShaderModule(device, m_resolveShader, nullptr);
        for (int i = 0; i < SCOPE_COUNT; i++) {
            vkd.DestroyImageView(device, m_scopeViews[i], nullptr);
            vkd.DestroyImage(device, m_scopeImages[i], nullptr);
            vkd.FreeMemory(device, m_scopeMemory[i], nullptr);
        }
        for (VkBuffer buffer : {m_histBuffer, m_waveBuffer, m_vecBuffer, m_controlBuffer, m_levelsBuffer})
            vkd.DestroyBuffer(device, buffer, nullptr);
        // Unmaps them too
        for (VkDeviceMemory memory : {m_histMemory, m_waveMemory, m_vecMemory, m_controlMemory, m_levelsMemory})
            vkd.FreeMemory(device, memory, nullptr);
    }
} // namespace vkBasalt
