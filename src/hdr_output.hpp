#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "auto_hdr_analyzer.hpp"
#include "logical_device.hpp"
#include "vulkan_include.hpp"

namespace vkBasalt
{
    class Config;

    // What a render pass needs to write an HDR swapchain image: the scene metrics its shader reads (from the adaptive
    // analyzer, or fixed values when adaptation is off) and the HDR metadata for the display. Used by the separate HDR pass
    // (NitCalibrationEffect) and, under Auto HDR, by the last effect of the chain when its shader converts to HDR itself.
    class HdrOutput
    {
    public:
        struct Info
        {
            LogicalDevice* pLogicalDevice;
            Config* pConfig;
            VkFormat sourceFormat;
            VkColorSpaceKHR sourceColorSpace;
            VkFormat destFormat;
            VkExtent2D imageExtent;
            const std::vector<VkImage>& inputImages; // measured by the analyzer, one per swapchain image
            bool autoHdrActive;
            bool passthrough; // native HDR shown as is, only measured
            const std::string& monitorName;
        };

        // Tone mapper index as in the hdrToneMapper option
        static constexpr int32_t kToneMapperFast = 1;

        explicit HdrOutput(const Info& info);
        ~HdrOutput();
        HdrOutput(const HdrOutput&)            = delete;
        HdrOutput& operator=(const HdrOutput&) = delete;

        // Records the measurement of inputImages[imageIndex], which must be in SHADER_READ_ONLY layout and visible to
        // compute shaders. Afterwards fragment shaders can read the metrics.
        void recordAnalysis(VkCommandBuffer commandBuffer, uint32_t imageIndex);
        // Per frame CPU work before imageIndex is submitted: metrics readback, next measurement, display metadata.
        void update(VkSwapchainKHR swapchain, uint32_t imageIndex);

        [[nodiscard]] VkFormat destFormat() const { return m_destFormat; }
        [[nodiscard]] int32_t toneMapperMode() const { return m_toneMapperMode; }
        [[nodiscard]] bool expandsHighlights() const { return m_expandsHighlights; }
        [[nodiscard]] VkDescriptorSetLayout metricsSetLayout() const;
        [[nodiscard]] VkDescriptorSet metricsSet(uint32_t imageIndex) const;
        [[nodiscard]] AutoHdrAnalyzer* analyzer() const { return m_analyzer.get(); }

        // Format that reads format's texels as linear light: its _SRGB twin for SDR images under Auto HDR (hardware
        // decode), otherwise format itself.
        static VkFormat analysisViewFormat(VkFormat format, VkColorSpaceKHR colorSpace, bool autoHdrActive);

    private:
        void createFixedMetrics(uint32_t imageCount);
        void recordFixedMetrics(VkCommandBuffer commandBuffer);

        LogicalDevice* pLogicalDevice;
        Config* m_pConfig;
        std::string m_monitorName;
        VkFormat m_destFormat;
        int32_t m_toneMapperMode;
        bool m_expandsHighlights = true;

        std::unique_ptr<AutoHdrAnalyzer> m_analyzer;
        std::vector<VkImageView> m_analysisViews;

        // Fixed metrics for when adaptation is off
        VkDescriptorSetLayout m_fixedSetLayout = VK_NULL_HANDLE;
        VkBuffer m_fixedBuffer                 = VK_NULL_HANDLE;
        VkDeviceMemory m_fixedMemory           = VK_NULL_HANDLE;
        VkDescriptorPool m_fixedPool           = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> m_fixedSets;
        bool m_fixedInitialized = false;
    };

    // An effect's fragment specialization constants plus those of hdr_output.h (tone mapper, highlight expansion),
    // unless the effect sets them itself.
    // Must outlive the pipeline creation.
    class HdrSpecialization
    {
    public:
        VkSpecializationInfo* extend(const VkSpecializationInfo* pInfo, const HdrOutput& hdrOutput);

    private:
        std::vector<VkSpecializationMapEntry> m_entries;
        std::vector<uint8_t> m_data;
        VkSpecializationInfo m_info{};
    };
} // namespace vkBasalt
