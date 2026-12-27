#pragma once

#include "vulkan_include.hpp"
#include "auto_hdr_analyzer.hpp"
#include "config.hpp"
#include "effect.hpp"
#include "imgui_file_browser.hpp"
#include "user_presets.hpp"
#include "imgui_hdr_pipeline.hpp"

#include "imgui.h"
#include "imgui_impl_vulkan.h"

#include <vector>
#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <unordered_map>

namespace vkBasalt
{
    struct LogicalDevice;
    struct LogicalSwapchain;
    class Config;

    // imgui_stats_tab.cpp, also for bug reports
    // The chain for display, with what was merged into each shader
    std::string runningEffects(const LogicalSwapchain& swapchain);
    const char* displayServerName();

    class ImGuiOverlay
    {
    public:
        ImGuiOverlay(LogicalDevice* pDevice, LogicalSwapchain* pSwapchain, Config* pConfig);
        ~ImGuiOverlay();

        void
        processFrame(VkCommandBuffer cmdBuf, uint32_t imageIndex, VkFormat format, uint32_t width, uint32_t height);
        void toggleOverlay();
        int getActiveTab() const { return m_activeTab; }
        void setActiveTab(int tab)
        {
            m_activeTab      = tab;
            m_forceSelectTab = true;
        }
        void initImGui(VkFormat format);
        void reinitImGui();
        void updateConfig(Config* pConfig)
        {
            m_pConfig = pConfig;
            // Both still show the old config
            m_chainCacheDirty   = true;
            m_pendingCacheClear = true;
        }
        void clearUnsavedChanges()
        {
            m_hasUnsavedChanges = false;
            m_previewDirty      = false;
            m_showCloseWarning  = false;
        }

        bool isOverlayOpen() const { return m_isOpen; }
        // Hands everything the user sees over to the overlay of the swapchain that replaces this one's. ImGui's own state
        // (open sections, scrolling, window) is in the shared context.
        void moveUiStateTo(ImGuiOverlay& next);
        // Destroys all Vulkan objects, what the user had on screen stays. The GPU must be done with them.
        void releaseResources();
        [[nodiscard]] VkSurfaceKHR surface() const { return m_surface; }
        // The message is drawn over the game for some seconds while the overlay is closed
        [[nodiscard]] bool showsMessage() const;
        void reopenAfterScreenshot()
        {
            if (m_reopenAfterScreenshot) m_isOpen = true;
            m_reopenAfterScreenshot = false;
        }
        bool isBindingKeys() const { return m_bindingField >= 0; }

    private:
        // Overlay window layout
        static constexpr float kDebounceDelay      = 0.25f;   // seconds before live preview triggers
        static constexpr float kSnapThreshold      = 150.0f;  // pixels from screen edge to trigger snap
        static constexpr float kMinWindowWidth     = 600.0f;  // minimum overlay window width
        static constexpr float kDefaultWindowWidth = 1080.0f; // default overlay window width
        static constexpr float kChainPanelWidth    = 260.0f;  // left panel width in shaders tab

        // Widget dimensions
        static constexpr float kSliderWidth       = 250.0f; // slider/combo width in calibration panels
        static constexpr float kIndentWidth       = 16.0f;  // indentation for nested controls
        static constexpr float kCategoryIndent    = 8.0f;   // indentation for category items
        static constexpr float kFileBrowserHeight = 200.0f; // file browser child window height
        static constexpr float kScopeMaxSize      = 512.0f; // max scope image display size
        static constexpr float kScopeMinSize      = 100.0f; // min scope image display size
        static constexpr float kScopeFallbackSize = 256.0f; // fallback scope size when window is tiny

        // Shader / font
        static constexpr float kBaseFontSize     = 13.0f; // default ImGui font size in pixels
        static constexpr float kDefaultFontScale = 1.1f;  // default font scale multiplier

        // Drag / step behavior
        static constexpr float kDragSpeedDivisor = 200.0f; // range / divisor = drag speed

        // Scale detection
        static constexpr float kMinScale           = 0.5f;  // minimum valid UI scale
        static constexpr float kFontScaleThreshold = 1.01f; // apply custom font above this effective size

        void updateInput(uint32_t width, uint32_t height);
        void drawUI();
        void drawShadersTab();
        void drawSettingsTab();
        // The Auto HDR tab (imgui_autohdr_tab.cpp) keeps the switch, test pattern and graphs in view above the settings
        struct HdrTab
        {
            bool gameIsHdr         = false;
            bool autoHdrActive     = false;
            bool manualCalibration = false; // native HDR game with a brightness of the user's choice
            bool active            = false; // the layer changes or measures the HDR image
            bool perGame           = false;
            HdrStatus status;
        };
        void drawAutoHdrTab();
        void drawHdrHeader(HdrTab& tab);
        void drawHdrPerGameSwitch(HdrTab& tab);
        void drawHdrBrightness(const HdrTab& tab);
        void drawHdrAdaptation(const HdrTab& tab);
        void drawHdrMonitor(const HdrTab& tab);
        void drawHdrDisplay(const HdrTab& tab);
        void drawHdrMetadataTest(const HdrTab& tab);
        void drawHdrParam(const EffectParamDesc& p, const HdrTab& tab);
        void drawSdrWhite(const EffectParamDesc& p, bool perGame);
        void drawPeakBrightness(const HdrTab& tab);
        void drawTestSceneControl();
        void drawScopes(); // imgui_scopes.cpp
        // imgui_hdr_status.cpp: what the HDR conversion does right now
        [[nodiscard]] HdrStatus currentHdrStatus() const;
        void drawHdrStatus(const HdrStatus& s);
        void drawHdrHistory(const HdrStatus& s);
        void drawSpeedNote(const HdrStatus& s);
        // Presets tab (imgui_presets_tab.cpp): the player's own ones and those of other players
        void drawPresetsTab();
        void drawPresetToolbar();
        void drawPresetInUse();
        void drawPresetRow(const UserPreset& preset, bool own);
        void refreshPresets();
        void savePresetAs(const std::string& name);
        void importPreset(const std::string& path);
        void exportPreset(const std::string& name);
        void applyPreset(bool loaded);
        std::string describeLook(std::string& problem) const;
        void shareLook();
        void showPresetMessage(const std::string& text, bool failed = false);
        void drawStyleTab();
        void drawStatsTab();
        void drawBugReportSection();
        void drawPerformanceSection();
        void sampleEffectTimings();
        void drawFp16EffectControl(Effect* effect);
        void drawFp16Settings();
        void drawFastPqSetting();
        void drawChainPanel();
        void drawEffectParamsPanel();
        void drawParamWidget(const EffectParamDesc* p, Effect* selectedEffect);
        void updateWindowLayout();
        void drawFooterButtons();
        void drawLegend();
        // imgui_fxaa_notice.cpp: tells that fxaa next to crystalclear was replaced, see Config::FxaaReplacement
        void drawFxaaQuestion();
        void drawFxaaMessage();
        void applyKeybind(int field, ImGuiKey key);
        void destroyRenderResources();
        void disableScopesOnClose();
        void setScopesEnabled(bool enabled);
        void invalidateScopeTextures();
        void setConfigDebounced(const std::string& key, const std::string& value, bool perGame);
        // For the settings in AutoHdrAnalyzer::Tuning: they apply in the next frames, normally without a rebuild
        void setHdrTuning(const std::string& key, const std::string& value, bool perGame);
        void setConfigImmediate(const std::string& key, const std::string& value, bool perGame);
        // Writes the live values of effect into the config, for saving. effect may be null.
        void storeParamsInConfig(const Effect* effect);
        void resetParamToConfig(const EffectParamDesc& p, bool perGame, Effect* effect = nullptr);
        void drawAdaptiveSlider(
            const char* id,
            const char* label,
            const char* key,
            float defaultVal,
            float minVal,
            float maxVal,
            const char* fmt,
            const char* tooltip,
            bool perGameCalib);
        void createRenderResources(VkFormat format);
        void resolveScales();
        void initImGuiBackend();

        double getUIParam(const std::string& key, Effect* effect);
        void setUIParam(const std::string& key, double val);

        LogicalDevice* m_pDevice;
        LogicalSwapchain* m_pSwapchain;
        ImGuiHdrPipeline m_hdrPipeline;
        VkSurfaceKHR m_surface;
        bool m_released = false;
        Config* m_pConfig;

        // FP16 before/after comparison for the per effect precision control (Shaders tab). Raw GPU ms per effect
        // name from timingMain, kept as a rolling window and restarted whenever the chain is re-recorded.
        static constexpr size_t kFp16Window = 60; // samples per side of the comparison
        static constexpr int kFp16Settle    = 10; // samples skipped after a rebuild (pipeline first use)
        struct Fp16Compare
        {
            std::string effect; // empty when no comparison is running
            bool beforeFp16       = false;
            bool afterFp16        = false;
            bool haveBefore       = false;
            bool done             = false;
            float beforeMs        = 0.0f;
            float afterMs         = 0.0f;
            uint64_t generationAt = 0; // timing generation when the setting changed
        };
        Fp16Compare m_fp16Cmp;

        // Graph of the AutoHDR tab, only filled while the tab is on screen
        struct HdrHistory
        {
            static constexpr size_t kSamples  = 200;
            static constexpr double kInterval = 0.05; // seconds, so the graph covers 10 s
            struct Sample
            {
                float average, white, top; // nits, top = pure white with highlights, in HDR games the brightest 1 %
            };
            std::array<Sample, kSamples> samples{};
            size_t next      = 0;
            size_t count     = 0;
            double lastTime  = 0.0;
            bool passthrough = false;

            // age 0 = newest
            [[nodiscard]] const Sample& at(size_t age) const { return samples[(next + kSamples - 1 - age) % kSamples]; }
        };
        HdrStatus m_lastHdrStatus;
        HdrHistory m_hdrHistory;
        std::unordered_map<std::string, std::vector<float>> m_timingHistory;
        uint64_t m_timingReadSerial = 0;
        uint64_t m_timingGeneration = 0;
        int m_timingSettle          = 0;

        static std::string doubleToConfigString(double val);
        std::atomic<bool> m_isOpen{false};
        bool m_isInitialized         = false;
        bool m_justOpened            = false;
        bool m_focusSearch           = false;
        float m_cursorScale          = 1.0f;
        bool m_cursorScaleExplicit   = false; // Cursor Area Scale set in the config, overrides live detection
        bool m_scaleProvisional      = false; // auto UI/font scale not yet based on the live display sizes
        float m_uiScale              = 1.0f;
        float m_fontScale            = 1.0f;
        float m_lastWidth            = 0.0f;
        VkFormat m_format            = VK_FORMAT_UNDEFINED;
        size_t m_selectedEffectIndex = 0;
        char m_searchFilter[256]     = {};
        int m_activeTab              = 0;
        bool m_forceSelectTab        = false;
        // -1=none, 0=toggle, 1=reload, 2=overlay, 3=screenshot, 4=autoHdr
        int m_bindingField = -1;

        bool m_hasUnsavedChanges      = false;
        bool m_previewDirty           = false;
        bool m_hdrRebuildPending      = false; // something changed that Apply HDR Changes has to rebuild for
        float m_lastChangeTime        = 0.0f;
        bool m_chainCacheDirty        = true;
        bool m_showCloseWarning       = false;
        bool m_reopenAfterScreenshot  = false;
        bool m_snapPending            = false;
        bool m_wasWindowMoving        = false;
        bool m_wasMouseDown           = false;
        ImVec2 m_lastWindowPos        = {0, 0};

        VkRenderPass m_renderPass = VK_NULL_HANDLE;
        std::vector<VkFramebuffer> m_framebuffers;
        std::vector<VkImageView> m_imageViews;
        std::vector<std::string> m_cachedChainList;
        std::vector<std::string> m_cachedAllEffects;
        std::string m_selectedEffectName;

        // Chain edits are applied once at end of frame. Enter/Space are nav activation keys and the
        // X11 backend reports them as held, so a mutation that moves the row under the nav cursor
        // would otherwise be reactivated on the next key repeat and toggle straight back.
        bool m_hasPendingChainEdit     = false;
        bool m_chainEditKeyLatch       = false;
        float m_chainEditCooldownUntil = 0.0f;
        std::vector<std::string> m_pendingChainList;

        std::unordered_map<std::string, double> m_uiParamCache;
        bool m_pendingCacheClear      = false;
        float m_windowWidth           = 0.0f;
        std::string m_windowSide      = "left";
        bool m_windowStateInitialized = false;

        std::array<ImTextureID, 3> m_scopeTextureIDs = {};
        std::vector<ImTextureID> m_pendingScopeTextureRemovals;
        bool m_scopeTexturesRegistered = false;
        void* m_lastAnalyzerPtr        = nullptr;

        bool m_scopesDrawn     = false; // the scopes were drawn in this frame
        bool m_scopesWereDrawn = false;

        FileBrowser m_lutBrowser{{".cube", ".png"}, {.label = "LUT folder", .folder = Config::lutDir()}};
        FileBrowser m_presetBrowser{".conf"};
        std::string m_presetImportFolder;             // the last import came from here
        FileBrowser m_screenshotBrowser;              // picks a folder
        std::vector<FileBrowser::Entry> m_lutChoices; // of the dropdown, read when it opens
        void drawLutFileWidget(const EffectParamDesc& p);

        std::string m_presetMessage; // about the last action in the Presets tab
        bool m_presetFailed = false;
        std::vector<UserPreset> m_ownPresets; // read when the tab opens and after every change
        std::vector<UserPreset> m_sharedPresets;
        int m_presetsFrame = -2;      // last frame that showed the tab
        std::string m_presetToDelete; // Delete was pressed once
        char m_presetFilter[64] = {};

        std::string m_reportText; // where the last bug report went, or why it could not be saved
        bool m_reportSaved = false;

        // Static shared resources across all overlays
        static VkDescriptorPool s_descriptorPool;
        static VkFormat s_pipelineFormat; // that ImGui's own pipeline draws into
        static int s_instanceCount;
        static bool s_showScopes; // of the Auto HDR tab, kept when a swapchain rebuild creates a new overlay
    };
} // namespace vkBasalt
