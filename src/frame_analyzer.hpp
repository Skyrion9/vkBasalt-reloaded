#pragma once

#include <array>
#include <vector>

#include "compute_pass.hpp"
#include "format.hpp"

namespace vkBasalt
{
    // Which image the scopes show, see g_scopeSource
    enum ScopeSource { ScopeSourceOutput = 0, ScopeSourceGame = 1 };

    // The scopes of the Auto HDR tab: histogram, waveform and vectorscope as images for ImGui, plus the levels as numbers.
    // Measures the presented image after the whole chain, or the game's image before it. Both are recorded and a host mapped
    // value picks one, so switching needs no rebuild and the chain itself is the same as without scopes.
    class FrameAnalyzer : public ComputePass
    {
    public:
        struct Image
        {
            std::vector<VkImage> images; // one per swapchain image
            VkFormat format     = VK_FORMAT_UNDEFINED;
            ColorSpaceMode mode = ColorSpaceMode::SDR_SRGB;
        };
        struct Info
        {
            LogicalDevice* pLogicalDevice;
            VkExtent2D extent;
            Image game;
            Image output;
            float codeNits;  // HdrPeak::codeNits
            float peakNits;  // the display's peak
            float whiteNits; // where white of an SDR game would be without the layer
        };

        // The scale all scopes share. Levels are nits on the HDR axis and percent of white on the SDR one.
        struct Axis
        {
            float topNits   = 0.0f; // 0 = SDR axis
            float whiteNits = 0.0f;
            float peakNits  = 0.0f;

            [[nodiscard]] bool isHdr() const { return topNits > 0.0f; }
            [[nodiscard]] float position(float level) const; // 0 to 1
            [[nodiscard]] float level(float position) const;
            // Where the vectorscope shows a color of an SDR game (linear, BT.709), 0 to 1 from the top left
            [[nodiscard]] std::array<float, 2> chroma(float r, float g, float b) const;
        };

        struct Levels
        {
            bool ready    = false;
            float average = 0.0f; // light, not code values
            float bright  = 0.0f; // the brightest 1 % starts here
            float highest = 0.0f; // brightest level with more than a few pixels
        };

        explicit FrameAnalyzer(const Info& info);
        ~FrameAnalyzer() override;

        void recordBeforeEffects(VkCommandBuffer commandBuffer, uint32_t imageIndex) override;
        void recordCommands(VkCommandBuffer commandBuffer, uint32_t imageIndex) override;
        void updatePass() override { updateControl(); }
        [[nodiscard]] std::string getName() const override { return "frame_analyzer"; }

        enum ScopeType { HISTOGRAM = 0, WAVEFORM = 1, VECTORSCOPE = 2, SCOPE_COUNT = 3 };

        // Expose raw handles for ImGui backend registration
        [[nodiscard]] VkImageView getScopeImageView(ScopeType type) const { return m_scopeViews[type]; }
        [[nodiscard]] VkSampler getScopeSampler() const { return m_sampler; }

        [[nodiscard]] const Axis& axis() const { return m_axis; }
        [[nodiscard]] Levels levels() const;

        void setEnabled(bool enabled) override
        {
            m_enabled = enabled;
            updateControl();
        }

        void setOverlayVisible(bool visible) override
        {
            m_overlayVisible = visible;
            updateControl();
        }

        FrameAnalyzer* asFrameAnalyzer() override { return this; }

    private:
        static constexpr VkDeviceSize HIST_SIZE  = 1024 * sizeof(uint32_t);
        static constexpr VkDeviceSize SCOPE_SIZE = 65536 * sizeof(uint32_t);
        static constexpr uint32_t SCOPE_DIM      = 256;
        static constexpr uint32_t kLevelBins     = 256;

        struct Source
        {
            Image image;
            std::vector<VkImageView> views;
            VkPipeline pipeline = VK_NULL_HANDLE;
            std::vector<VkDescriptorSet> sets; // one per swapchain image
        };

        // Layout of the constants in the shaders
        struct SpecData
        {
            uint32_t width;
            uint32_t height;
            int32_t hardwareDecoded;
            uint32_t passSource;
            float whiteNits;
            float topNits;
            float codeNits;
            float chromaZoom;
            int32_t colorSpaceMode;
        };

        LogicalDevice* m_pDevice;
        VkExtent2D m_extent;
        float m_codeNits;
        Axis m_axis;
        std::array<Source, 2> m_sources; // index = ScopeSource
        bool m_overlayVisible = true;

        VkBuffer m_histBuffer          = VK_NULL_HANDLE;
        VkBuffer m_waveBuffer          = VK_NULL_HANDLE;
        VkBuffer m_vecBuffer           = VK_NULL_HANDLE;
        VkBuffer m_controlBuffer       = VK_NULL_HANDLE; // host mapped: 0 = no measuring, else ScopeSource + 1
        VkBuffer m_levelsBuffer        = VK_NULL_HANDLE; // host mapped copy of the luminance histogram
        VkDeviceMemory m_histMemory    = VK_NULL_HANDLE;
        VkDeviceMemory m_waveMemory    = VK_NULL_HANDLE;
        VkDeviceMemory m_vecMemory     = VK_NULL_HANDLE;
        VkDeviceMemory m_controlMemory = VK_NULL_HANDLE;
        VkDeviceMemory m_levelsMemory  = VK_NULL_HANDLE;
        uint32_t* m_mappedControl      = nullptr;
        uint32_t* m_mappedLevels       = nullptr;

        std::array<VkImage, SCOPE_COUNT> m_scopeImages{};
        std::array<VkImageView, SCOPE_COUNT> m_scopeViews{};
        std::array<VkDeviceMemory, SCOPE_COUNT> m_scopeMemory{};

        VkShaderModule m_accumShader       = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_accumDSL   = VK_NULL_HANDLE;
        VkPipelineLayout m_accumLayout     = VK_NULL_HANDLE;
        VkShaderModule m_resolveShader     = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_resolveDSL = VK_NULL_HANDLE;
        VkPipelineLayout m_resolveLayout   = VK_NULL_HANDLE;
        VkPipeline m_resolvePipeline       = VK_NULL_HANDLE;
        VkDescriptorSet m_resolveSet       = VK_NULL_HANDLE;
        VkDescriptorPool m_pool            = VK_NULL_HANDLE;
        VkSampler m_sampler                = VK_NULL_HANDLE;

        void updateControl();
        void createBuffers();
        void createScopeImages();
        void createLayouts();
        VkPipeline createPipeline(VkShaderModule module, VkPipelineLayout layout, const SpecData& spec);
        void createSource(ScopeSource index);
        void createResolveSet();
        void recordAccumulate(VkCommandBuffer commandBuffer, const Source& source, uint32_t imageIndex);
    };
} // namespace vkBasalt
