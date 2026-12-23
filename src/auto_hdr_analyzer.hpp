#pragma once
#include "logical_device.hpp"
#include "config.hpp"
#include <vulkan/vulkan_core.h>
#include <chrono>
#include <vector>

namespace vkBasalt
{

    class AutoHdrAnalyzer
    {
    public:
        struct AdaptiveRange
        {
            float defaultVal;
            float minVal;
            float maxVal;
        };

        // Speed is a rate per second (3x faster toward bright scenes).
        // peakScale is inverted: 1.0 means fixed display peak (no adaptation), 0.0 means full.
        static constexpr AdaptiveRange kAdaptiveSpeed{4.0f, 0.05f, 15.0f};
        static constexpr AdaptiveRange kAdaptivePeakScale{0.3f, 0.0f, 1.0f};
        static constexpr AdaptiveRange kAdaptiveMidtoneRange{0.5f, 0.0f, 0.5f};
        // Defaults for native HDR games. Their image is bright already, so the lift is smaller and settles more slowly.
        static constexpr float kNativeHdrSpeed        = 3.0f;
        static constexpr float kNativeHdrMidtoneRange = 0.2f;
        // Share of the way from SDR white to the display peak that white is expanded by. 0 = off.
        static constexpr AdaptiveRange kHighlightStrength{1.0f, 0.0f, 1.0f};

        AutoHdrAnalyzer(
            LogicalDevice* pDevice,
            VkExtent2D extent,
            uint32_t imageCount,
            Config* pConfig,
            int32_t sourceColorSpace,
            bool hardwareDecoded, // the views passed to updateInputViews are _SRGB
            int32_t sampleStride, // pixels between histogram samples per axis
            float peakNits,       // brightest level the display shows
            int32_t calibrationMode = 0);
        ~AutoHdrAnalyzer();

        void recordCommands(VkCommandBuffer cmdBuf, VkImageView inputImageView, uint32_t imageIndex);
        void updateInputViews(const std::vector<VkImageView>& inputImageViews);
        // Copies imageIndex's readback slot into the CPU side cache. Call before submitting imageIndex: its
        // previous submission has completed (the image was re-acquired), so the slot holds finished results
        // while slots of in flight frames are left alone. All getters read the cache.
        void readbackMetrics(uint32_t imageIndex);
        // Decides whether imageIndex's next submission measures the scene and stores the time since the last measurement
        // for its adaptation step. Call before submitting imageIndex.
        void updateFrameSlot(uint32_t imageIndex);
        static float readHighlightStrength(Config* pConfig);
        // Highlights of native HDR games above the display's peak: true = cut off, false = BT.2390 roll off.
        static bool readHighlightClip(Config* pConfig);
        void getCurrentMetrics(float& outWhite, float& outPeak, float& outIntensity) const;
        void getTargetMetrics(float& outWhite, float& outPeak) const;
        bool getUpdatedMetadata(float& outPeak, float& outWhite);

        [[nodiscard]] VkDescriptorSetLayout getMetricsSetLayout() const { return m_metricsSetLayout; }
        [[nodiscard]] VkDescriptorSet getMetricsDescriptorSet(uint32_t imageIndex) const
        {
            return m_metricsDescriptorSets[imageIndex];
        }

    private:
        LogicalDevice* pLogicalDevice;
        uint32_t m_imageCount;

        // Samples one accumulate workgroup takes per axis: 16 threads * 4 blocks (see the shader)
        static constexpr uint32_t kAccumulateGroupSamples = 64;

        struct AccumulateSpecData
        {
            uint32_t width;
            uint32_t height;
            int32_t hardwareDecoded;
            int32_t stride;
            int32_t sourceColorSpace;
        };
        struct ReduceSpecData
        {
            float adaptationSpeed;
            float targetWhite;
            float targetPeak;
            float peakScale;
            float midtoneRange;
            int32_t calibrationMode;
            int32_t sdrSource;
            float highlightStrength;
            int32_t trackContentPeak;
        };

        AccumulateSpecData m_accSpecData{};
        std::vector<VkSpecializationMapEntry> m_accSpecMapEntries;
        VkSpecializationInfo m_accSpecInfo{};

        ReduceSpecData m_redSpecData{};
        std::vector<VkSpecializationMapEntry> m_redSpecMapEntries;
        VkSpecializationInfo m_redSpecInfo{};

        VkSampler m_sampler = VK_NULL_HANDLE;

        VkPipeline m_accumulatePipeline     = VK_NULL_HANDLE;
        VkPipeline m_reducePipeline         = VK_NULL_HANDLE;
        VkPipelineLayout m_accumulateLayout = VK_NULL_HANDLE;
        VkPipelineLayout m_reduceLayout     = VK_NULL_HANDLE;

        VkBuffer m_histogramBuffer            = VK_NULL_HANDLE;
        VkBuffer m_temporalBuffer             = VK_NULL_HANDLE;
        VkBuffer m_metricsBuffer              = VK_NULL_HANDLE;
        VkBuffer m_stagingMetricsBuffer       = VK_NULL_HANDLE;
        VkDeviceMemory m_stagingMetricsMemory = VK_NULL_HANDLE;
        void* m_mappedMetrics                 = nullptr; // kMetricsSlotSize bytes per swapchain image
        static constexpr VkDeviceSize kMetricsSlotSize = 32;
        // CPU written per frame data, one slot per swapchain image like the readback above. The command buffers are
        // prerecorded, so a frame skips the measurement through indirect dispatches of zero workgroups.
        struct FrameSlot
        {
            VkDispatchIndirectCommand accumulate;
            uint32_t padding0;
            VkDispatchIndirectCommand reduce;
            uint32_t padding1;
            float deltaTime; // layout shared with auto_hdr_reduce.comp.glsl
        };
        VkDispatchIndirectCommand m_accumulateGroups{};
        VkBuffer m_frameSlotBuffer       = VK_NULL_HANDLE;
        VkDeviceMemory m_frameSlotMemory = VK_NULL_HANDLE;
        void* m_mappedFrameSlots         = nullptr;
        VkDeviceSize m_frameSlotStride   = 0;
        std::chrono::steady_clock::time_point m_lastFrame{};
        std::chrono::steady_clock::time_point m_lastMeasurement{};
        bool m_measuredLastFrame              = false;
        float m_metrics[8]                    = {};      // last completed readback, see readbackMetrics
        float m_lastPeak                      = -1.0f;
        float m_lastWhite                     = -1.0f;
        VkDeviceMemory m_histogramMemory      = VK_NULL_HANDLE;
        VkDeviceMemory m_temporalMemory       = VK_NULL_HANDLE;
        VkDeviceMemory m_metricsMemory        = VK_NULL_HANDLE;

        VkDescriptorSetLayout m_accumulateSetLayout = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_reduceSetLayout     = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_metricsSetLayout    = VK_NULL_HANDLE;
        VkDescriptorPool m_descriptorPool           = VK_NULL_HANDLE;

        std::vector<VkDescriptorSet> m_accumulateSets;
        std::vector<VkDescriptorSet> m_reduceSets;
        std::vector<VkDescriptorSet> m_metricsDescriptorSets;

        VkShaderModule m_accumulateModule = VK_NULL_HANDLE;
        VkShaderModule m_reduceModule     = VK_NULL_HANDLE;

        VkBuffer createBuffer(
            VkDeviceSize size,
            VkBufferUsageFlags usage,
            VkDeviceMemory& memory,
            VkMemoryPropertyFlags memProps = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    };

} // namespace vkBasalt
