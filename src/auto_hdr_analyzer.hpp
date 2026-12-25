#pragma once
#include "logical_device.hpp"
#include "config.hpp"
#include <vulkan/vulkan_core.h>
#include <array>
#include <chrono>
#include <vector>

namespace vkBasalt
{

    // What the HDR output does to the image right now, for the AutoHDR tab. Levels are in nits.
    struct HdrStatus
    {
        bool ready       = false; // false until the first measurement is back from the GPU
        bool measured    = false; // adaptive, otherwise the values are fixed and nothing is known about the scene
        bool nativeHdr   = false;
        bool passthrough = false; // native HDR shown as it is: no lift and no white level

        // The game's image, before the conversion
        float average  = 0.0f;
        float p99      = 0.0f; // the brightest 1 % starts here
        float stops    = 0.0f; // average compared with mid grey
        float eyeStops    = 0.0f; // what the eye is used to with eye adaptation, otherwise the same as stops
        float usedStops   = 0.0f; // what the lift and the highlights react to, between the two
        float eyeExposure = 0.0f; // stops the eye adaptation adds or takes away
        float gamePeak = 0.0f; // brightest level of a native HDR game including the gain, 0 = unknown

        float whitePoint = 0.0f; // before the lift
        float white      = 0.0f; // after it
        float peak       = 0.0f; // brightest level the display shows
        float shownWhite = 0.0f; // where pure white ends up, highlights and fitting to the peak included

        float highlights           = 0.0f; // what the expansion adds to pure white
        float highlightStrength    = 0.0f; // option in use
        float peakStability        = 0.0f; // option in use
        float midtoneRange         = 0.0f; // option in use
        float eyeAdaptation        = 0.0f; // option in use
        float highlightReduction   = 0.0f; // share of the expansion that is taken away, 0 to 1
        float possibleReduction    = 0.0f; // the same with a peak stability of 0
        float metadataPeak         = 0.0f; // MaxCLL
        float metadataFrameAverage = 0.0f; // MaxFALL
    };

    class AutoHdrAnalyzer
    {
    public:
        // Layout of the metrics buffer, same as in auto_hdr_reduce.comp.glsl. 1.0 = 100 nits
        enum Metric {
            TargetWhite,
            TargetPeak,
            SceneExpansion,
            MeasuredAverage,
            MeasuredP99,
            ContentPeakPq,
            FastCompression,
            HighlightGain,
            EyeStops,
            NativeGain,
            MetricCount
        };
        using Metrics = std::array<float, MetricCount>;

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

        // Eye adaptation. 0 = off, the image then only follows the scene. The seconds are time constants toward dark and toward
        // bright scenes. The default is for SDR games, see nativeEyeAdaptationDefault.
        static constexpr AdaptiveRange kEyeAdaptation{0.0f, 0.0f, 1.0f};
        static constexpr AdaptiveRange kEyeSeconds{4.0f, 0.5f, 20.0f};
        static constexpr AdaptiveRange kEyeBrightSeconds{0.3f, 0.03f, 3.0f};

        // The settings that apply while the game runs, without a rebuild. Layout shared with auto_hdr_reduce.comp.glsl.
        struct Tuning
        {
            float adaptationSpeed; // rate (1/tau) per second
            float targetWhite;     // 1.0 = 100 nits
            float peakScale;
            float midtoneRange;
            float highlightStrength;
            float eyeAdaptation;
            float eyeSeconds;
            float eyeBrightSeconds;
        };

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
        // Takes over changed settings, from the next measurement on
        void readTuning(Config* pConfig);
        static float readHighlightStrength(Config* pConfig);
        // hdrEyeAdaptation in SDR games, hdrEyeAdaptationNative in native HDR games. 0 while the game's own HDR is wanted as it is.
        static float readEyeAdaptation(Config* pConfig, bool nativeHdr);
        // On in Scene Analysis. Manual Calibration has its own lift for dark scenes, it is off there.
        static float nativeEyeAdaptationDefault(Config* pConfig);
        // Stops of exposure for an eye that is used to eyeStops, same as in auto_hdr_reduce.comp.glsl
        static float eyeExposure(float eyeStops, bool nativeHdr);
        // Highlights of native HDR games above the display's peak: true = cut off, false = BT.2390 roll off.
        static bool readHighlightClip(Config* pConfig);
        [[nodiscard]] const Metrics& metrics() const { return m_metrics; }
        // Everything except shownWhite and gamePeak, which depend on the output shader
        [[nodiscard]] HdrStatus status() const;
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
            float targetPeak;
            int32_t calibrationMode;
            int32_t sdrSource;
            int32_t trackContentPeak;
        };

        Tuning m_tuning{};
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
        static constexpr VkDeviceSize kMetricsSlotSize = sizeof(Metrics);
        // CPU written per frame data, one slot per swapchain image like the readback above. The command buffers are
        // prerecorded, so a frame skips the measurement through indirect dispatches of zero workgroups.
        struct FrameSlot
        {
            VkDispatchIndirectCommand accumulate;
            uint32_t padding0;
            VkDispatchIndirectCommand reduce;
            uint32_t padding1;
            float deltaTime; // layout shared with auto_hdr_reduce.comp.glsl
            Tuning tuning;
        };
        VkDispatchIndirectCommand m_accumulateGroups{};
        VkBuffer m_frameSlotBuffer       = VK_NULL_HANDLE;
        VkDeviceMemory m_frameSlotMemory = VK_NULL_HANDLE;
        void* m_mappedFrameSlots         = nullptr;
        VkDeviceSize m_frameSlotStride   = 0;
        std::chrono::steady_clock::time_point m_lastFrame{};
        std::chrono::steady_clock::time_point m_lastMeasurement{};
        bool m_measuredLastFrame              = false;
        Metrics m_metrics                     = {}; // last completed readback, see readbackMetrics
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
