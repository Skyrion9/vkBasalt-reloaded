#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "auto_hdr_analyzer.hpp"
#include "auto_hdr_curve.hpp"
#include "hdr_detect.hpp"
#include "logical_device.hpp"
#include "vulkan_include.hpp"

namespace vkBasalt
{
    class Config;

    // What a render pass needs to write an HDR swapchain image: the scene metrics its shader reads (from the adaptive
    // analyzer, or fixed values when adaptation is off) and the HDR metadata for the display. Used by the separate HDR pass
    // (NitCalibrationEffect) and by the last effect of the chain when its shader does that work itself.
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
            HdrPeak peak; // brightest level the display shows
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
        [[nodiscard]] float peakNits() const { return m_peakNits; }
        [[nodiscard]] float displayCodeNits() const { return m_displayCodeNits; } // see HdrPeak::codeNits
        [[nodiscard]] bool appliesGain() const { return m_appliesGain; }
        [[nodiscard]] bool clipsHighlights() const { return m_clipsHighlights; }
        [[nodiscard]] VkDescriptorSetLayout metricsSetLayout() const;
        [[nodiscard]] VkDescriptorSet metricsSet(uint32_t imageIndex) const;
        // Whether the current settings of AutoHdrAnalyzer::Tuning can apply without a rebuild. Not without the analyzer, and not
        // when the highlight expansion or the eye adaptation of a native HDR game was turned on or off: the shader is built without
        // it at 0, so that it costs nothing.
        [[nodiscard]] bool canTuneLive() const;
        // For the AutoHDR tab, measured or fixed
        [[nodiscard]] HdrStatus status() const;
        // Of the last frame whose measurement is back. Empty in native HDR games.
        [[nodiscard]] std::optional<AutoHdrCurve> autoHdrCurve() const;

        // Whether native HDR games keep their own calibration: calibration off, Scene Analysis or a paused calibration
        static bool calibrationPassthrough(Config* pConfig);
        // Whether the output changes the brightness of the image. In Scene Analysis only the eye adaptation does.
        static bool wantsGain(Config* pConfig, bool autoHdrActive);
        // The user wants no HDR processing of native HDR games. The image may still be encoded for the display.
        static bool calibrationOff(Config* pConfig);

        // Format that reads format's texels as linear light: its _SRGB twin for SDR images under Auto HDR (hardware
        // decode), otherwise format itself.
        static VkFormat analysisViewFormat(VkFormat format, VkColorSpaceKHR colorSpace, bool autoHdrActive);

    private:
        void createFixedMetrics(uint32_t imageCount);
        void writeFixedMetrics();

        LogicalDevice* pLogicalDevice;
        std::shared_ptr<Config> m_pConfig; // read while the chain runs, also after a reload replaced it
        float m_peakNits;
        float m_displayCodeNits;
        bool m_passthrough; // native HDR with the game's own calibration
        bool m_appliesGain;
        bool m_nativeHdr = false; // the game itself outputs HDR
        VkFormat m_destFormat;
        uint32_t m_tuningRevision = 0;
        int32_t m_toneMapperMode;
        bool m_expandsHighlights = true;
        bool m_clipsHighlights   = false; // native HDR above the display peak: clip instead of roll off

        std::unique_ptr<AutoHdrAnalyzer> m_analyzer;
        std::vector<VkImageView> m_analysisViews;

        // Fixed metrics for when adaptation is off
        VkDescriptorSetLayout m_fixedSetLayout = VK_NULL_HANDLE;
        VkBuffer m_fixedBuffer                 = VK_NULL_HANDLE;
        VkDeviceMemory m_fixedMemory           = VK_NULL_HANDLE;
        VkDescriptorPool m_fixedPool           = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> m_fixedSets;
        AutoHdrAnalyzer::Metrics m_fixedMetrics{};
    };
} // namespace vkBasalt
