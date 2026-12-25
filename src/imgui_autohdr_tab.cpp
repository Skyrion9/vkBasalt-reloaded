#include "imgui_overlay.hpp"
#include "imgui_widgets.hpp"

#include "imgui.h"
#include "imgui_impl_vulkan.h"

#include <math.h>

#include <string>
#include <algorithm>
#include <future>
#include <iterator>
#include <utility>

#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "format.hpp"
#include "overlay_manager.hpp"
#include "config.hpp"
#include "frame_analyzer.hpp"
#include "hdr_detect.hpp"
#include "effect_nit_calibration.hpp"
#include "auto_hdr_analyzer.hpp"
#include "imgui_hdr_status.hpp"
#include "display_info.hpp"
#include "effect_hdr_debug.hpp"
#include "test_scene.hpp"

namespace vkBasalt
{
    namespace
    {
        // Range of the SDR white point slider, in percent of the automatic white point
        constexpr float kMinWhitePercent = 50.0f;
        constexpr float kMaxWhitePercent = 200.0f;
    } // namespace

    void ImGuiOverlay::drawTestSceneControl()
    {
        static constexpr const char* kNames[] = {"Off", "Dark", "Normal", "Bright", "Dark and bright, 10 s each"};
        const int current = std::clamp(g_testScene.load(), 0, static_cast<int>(std::size(kNames)) - 1);
        ImGui::PushItemWidth(kSliderWidth);
        if (ImGui::BeginCombo("Test Pattern##scene", kNames[current])) {
            for (int i = 0; i < static_cast<int>(std::size(kNames)); i++) {
                if (ImGui::Selectable(kNames[i], i == current) && i != current) {
                    g_testScene.store(i);
                    // Between two scenes nothing is rebuilt, so the adaptation goes on
                    if (i == TestSceneOff || current == TestSceneOff) g_triggerSoftReload = true;
                }
                if (i == current) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
            ImGui::SetTooltip(
                "Shows a dark, medium or bright field with a white window and a grey ramp instead of the game,\n"
                "to try the settings below.\n"
                "Stays on when you close the overlay, until you turn it off here or end the game.");
        }
        if (current != TestSceneOff) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.2f, 1.0f), "replaces the game's image");
        }
    }

    void ImGuiOverlay::drawAutoHdrTab()
    {
        ImGui::Text("Auto HDR & Display Calibration");
        ImGui::Separator();
        ImGui::Spacing();

        bool gameIsHDR = false;
        if (m_pSwapchain) {
            ColorSpaceMode srcCsm = getColorSpaceMode(m_pSwapchain->sourceFormat, m_pSwapchain->sourceColorSpace);
            gameIsHDR             = (srcCsm != ColorSpaceMode::SDR_SRGB);
        }

        // After a rebuild the first measurement takes a few frames. Showing the last values until then keeps the layout still.
        const HdrStatus measured = currentHdrStatus();
        if (measured.ready || !m_pSwapchain || (!m_pSwapchain->autoHdrActive && !gameIsHDR)) m_lastHdrStatus = measured;
        const HdrStatus hdrStatus = m_lastHdrStatus;

        //  1 - Status + HDR toggle
        if (ImGui::CollapsingHeader("Status", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_pSwapchain) {
                // Compact status line with color indicator
                if (gameIsHDR) {
                    ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Game: Native HDR");
                } else if (m_pSwapchain->autoHdrActive) {
                    ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Game: SDR -> Auto HDR");
                } else {
                    ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "Game: SDR");
                }
                ImGui::SameLine();

                // Auto HDR toggle inline
                const bool autoHdrSupported = m_pSwapchain->autoHdrSupported;
                ImGui::BeginDisabled(gameIsHDR || !autoHdrSupported);
                bool autoHdr     = m_pConfig->getOption<bool>("autoHdr", true);
                bool forceHdrPgo = (std::getenv("VKBASALT_FORCE_HDR_PGO") != nullptr);

                // Reflect forced PGO state in the UI (Works regardless of this but helpful for debug)
                if (forceHdrPgo) autoHdr = true;

                if (ImGui::Checkbox("Auto HDR", &autoHdr)) {
                    m_pConfig->setOption("autoHdr", autoHdr ? "on" : "off");
                    m_pConfig->savePerGame();
                    invalidateScopeTextures();
                    if (m_pSwapchain) m_pSwapchain->forceSwapchainRebuild = true;
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    if (gameIsHDR) {
                        ImGui::SetTooltip("Disabled: Game is already outputting HDR.");
                    } else if (!autoHdrSupported) {
                        ImGui::SetTooltip(
                            "Disabled: HDR output needs a native Wayland surface (not X11/Xwayland)\n"
                            "and driver support for HDR swapchains.");
                    }
                }

                if (forceHdrPgo) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.9f, 0.5f, 0.1f, 1.0f), "(PGO Forced)");
                }

                // Source -> Output format line
                ImGui::TextDisabled(
                    "Source:  %s / %s", formatName(m_pSwapchain->sourceFormat),
                    colorSpaceName(m_pSwapchain->sourceColorSpace));
                ImGui::TextDisabled(
                    "Output:  %s / %s", formatName(m_pSwapchain->destFormat),
                    m_pSwapchain->displayEncoded ? "Encoded for this display"
                                                 : colorSpaceName(m_pSwapchain->destColorSpace));

                // Support flags on one line
                ImGui::TextDisabled(
                    "Mutable: %s | hdr_metadata: %s | State: %s",
                    m_pSwapchain->pLogicalDevice->supportsMutableFormat ? "YES" : "NO",
                    m_pSwapchain->pLogicalDevice->supportsHdrMetadata ? "YES" : "NO",
                    m_pSwapchain->autoHdrActive ? "ACTIVE" : "idle");
            } else {
                ImGui::TextDisabled("No active swapchain.");
            }
        }

        ImGui::Spacing();

        // 2 - HDR Pipeline
        if (ImGui::CollapsingHeader("HDR Pipeline & Metadata", ImGuiTreeNodeFlags_DefaultOpen)) {
            // Shared async state for EDID capabilities (accessible to both active and inactive UI blocks)
            static DisplayHdrCapabilities displayCaps;
            static std::shared_future<DisplayHdrCapabilities> capsFuture;
            if (!capsFuture.valid()) {
                std::string uiMonitorName = m_pSwapchain ? m_pSwapchain->monitorName : "";
                capsFuture                = std::async(
                    std::launch::async, [uiMonitorName]() { return readDisplayHdrCapabilities(uiMonitorName); });
            }
            if (capsFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                displayCaps = capsFuture.get();
            } else {
                displayCaps.source = "loading";
            }

            bool hdrActive        = m_pSwapchain && m_pSwapchain->autoHdrActive;
            auto calibModeCheck   = m_pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
            bool isPipelineActive = hdrActive || (gameIsHDR && calibModeCheck != "off");

            // Adaptive analysis status
            if (hdrStatus.measured && isPipelineActive) {
                const float sentWhite = hdrStatus.metadataFrameAverage;
                const float sentPeak  = hdrStatus.metadataPeak;

                ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Adaptive Analysis: ACTIVE");
                ImGui::Spacing();
                ImGui::TextDisabled("Metadata Sent -> Display Reported:");

                // MaxCLL comparison (Use sentPeak, which is the expanded target value)
                const float usablePeak = m_pSwapchain->hdrPeak.nits;
                bool peakOk            = sentPeak <= usablePeak * 1.1f;
                ImGui::Text(
                    "  MaxCLL:  %.0f nits  ->  Display max: %.0f nits %s", sentPeak, usablePeak,
                    peakOk ? "" : "(EXCEEDS)");
                if (!peakOk) ImGui::SameLine();
                if (!peakOk) ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.2f, 1.0f), "!");

                // MaxFALL comparison (Use sentWhite, which is the expanded target value)
                bool whiteOk =
                    displayCaps.maxFrameAvgLuminance <= 0 || sentWhite <= displayCaps.maxFrameAvgLuminance * 1.1f;
                ImGui::Text(
                    "  MaxFALL: %.0f nits  ->  Display FALL: %.0f nits %s", sentWhite, displayCaps.maxFrameAvgLuminance,
                    whiteOk ? "" : "(EXCEEDS)");
                if (!whiteOk) ImGui::SameLine();
                if (!whiteOk) ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.2f, 1.0f), "!");

                // Static metadata on one line
                ImGui::TextDisabled("  Primaries: BT.2020 | White: D65 | Min: 0.0001 nits");

                ImGui::Spacing();

                // EDID status
                if (displayCaps.source != "fallback") {
                    ImGui::TextDisabled(
                        "EDID: %s%s%s | Max %.0f | FALL %.0f | Min %.4f nits", displayCaps.pqSupported ? "PQ" : "",
                        (displayCaps.pqSupported && displayCaps.hlgSupported) ? "+" : "",
                        displayCaps.hlgSupported ? "HLG" : "", displayCaps.maxLuminance,
                        displayCaps.maxFrameAvgLuminance, displayCaps.minLuminance);
                    if (!displayCaps.monitorName.empty()) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%s)", displayCaps.monitorName.c_str());
                    }
                } else {
                    ImGui::TextDisabled("EDID: Could not read from /sys/class/drm");
                }

                if (ImGui::Button("Recheck EDID")) {
                    std::string uiMonitorName = m_pSwapchain ? m_pSwapchain->monitorName : "";
                    displayCaps               = readDisplayHdrCapabilities(uiMonitorName);
                    capsFuture                = std::async(
                        std::launch::async, [uiMonitorName]() { return readDisplayHdrCapabilities(uiMonitorName); });
                }

                // Visual verification as tooltip on a small text
                ImGui::TextDisabled("How to verify display is using metadata:");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "If your display supports local dimming, watch the dimming zones respond\n"
                        "when bright highlights appear on screen. If they pulse or react to scene\n"
                        "changes, the metadata is being consumed. If dimming is static regardless\n"
                        "of content, the display firmware is ignoring the metadata and using its\n"
                        "own internal scene analysis.");
                }
            } else if (isPipelineActive) {
                ImGui::TextDisabled("Analyzer not active (adaptive analysis may be disabled).");
            } else if (m_pSwapchain) {
                ImGui::TextDisabled("HDR Pipeline inactive. No metadata is being sent.");

                if (displayCaps.source != "fallback" && displayCaps.source != "loading") {
                    ImGui::TextDisabled(
                        "EDID: HDR %s | Max %.0f nits | %s%s%s", displayCaps.hdrSupported ? "YES" : "NO",
                        displayCaps.maxLuminance, displayCaps.pqSupported ? "PQ" : "",
                        (displayCaps.pqSupported && displayCaps.hlgSupported) ? "+" : "",
                        displayCaps.hlgSupported ? "HLG" : "");
                } else if (displayCaps.source == "loading") {
                    ImGui::TextDisabled("EDID: Loading display capabilities...");
                }
            }
        }

        ImGui::Spacing();

        // 3- Calibration
        bool isNativeHdr     = gameIsHDR;
        bool isAutoHdrActive = m_pSwapchain && m_pSwapchain->autoHdrActive;

        auto calibMode           = m_pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
        bool isCalibrationActive = isAutoHdrActive || (isNativeHdr && calibMode != "off");
        bool showManualSliders   = isAutoHdrActive || (calibMode == "manual");

        if (ImGui::CollapsingHeader("Calibration", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool calibDisabled = (!isNativeHdr && !isAutoHdrActive);
            ImGui::BeginDisabled(calibDisabled);

            if (isAutoHdrActive) {
                ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Mode: Auto HDR (SDR -> HDR Expansion)");
            } else if (isNativeHdr) {
                int modeIdx             = (calibMode == "manual") ? 1 : (calibMode == "off" ? 2 : 0);
                const char* modeNames[] = {"Scene Analysis", "Manual Calibration", "Off"};
                ImGui::PushItemWidth(kSliderWidth);
                if (ImGui::BeginCombo("Native HDR Mode", modeNames[modeIdx])) {
                    for (int i = 0; i < 3; i++) {
                        bool is_sel = (modeIdx == i);
                        if (ImGui::Selectable(modeNames[i], is_sel)) {
                            std::string newMode = (i == 0) ? "passthrough" : (i == 1 ? "manual" : "off");
                            m_pConfig->setOption("hdrCalibrationMode", newMode);
                            g_manualCalibrationPaused = false; // an explicit choice wins over the hotkey
                            m_pConfig->savePerGame();
                            invalidateScopeTextures();
                            g_triggerSoftReload = true;
                        }
                        if (is_sel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::PopItemWidth();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                    ImGui::SetTooltip(
                        "Scene Analysis: Keeps the game's own HDR calibration. Eye Adaptation brightens dark scenes "
                        "and\n"
                        "dims glaring ones, then highlights brighter than your display are rolled off.\n"
                        "Set Eye Adaptation to 0 to see the image as the game made it.\n\n"
                        "Manual Calibration: Apply a custom brightness with the SDR white point.\n"
                        "Use this if the game lacks its own HDR calibration slider.\n\n"
                        "Off: No brightness changes, no measuring. On KDE the image of Wine games is still converted\n"
                        "for your display, otherwise the desktop can cut off its highlights.\n\n"
                        "The AutoHDR key switches between Manual Calibration and the game's own HDR.\n"
                        "It does nothing in the other two modes.");
                }
                if (calibMode == "manual" && g_manualCalibrationPaused.load()) {
                    ImGui::TextColored(
                        ImVec4(0.9f, 0.6f, 0.2f, 1.0f),
                        "Manual Calibration paused by the AutoHDR key (showing game HDR)");
                }
            }
            ImGui::EndDisabled();

            if (!isCalibrationActive) {
                ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.2f, 1.0f), "Calibration INACTIVE (effect not in chain)");
            } else if (!showManualSliders) {
                ImGui::TextDisabled("The game's own calibration is used. Manual sliders hidden.");
            }
            ImGui::Spacing();

            // General settings & Scene Analysis (enabled as long as calibration is active)
            ImGui::BeginDisabled(!isCalibrationActive);

            // Multi-Monitor Target Selection
            std::vector<DisplayHdrInfo> allDisplays = getAllDetectedHdrDisplays();
            if (allDisplays.size() > 1) {
                auto currentTarget      = m_pConfig->getOption<std::string>("targetHdrDisplay", "auto");
                std::string previewText = (currentTarget == "auto") ? "Auto-Detect (First HDR)" : currentTarget;

                ImGui::PushItemWidth(kSliderWidth);
                if (ImGui::BeginCombo("Target HDR Display", previewText.c_str())) {
                    if (ImGui::Selectable("Auto-Detect (First HDR)", currentTarget == "auto")) {
                        m_pConfig->setOption("targetHdrDisplay", "auto");
                        m_pConfig->savePerGame();
                        g_triggerSoftReload = true;
                    }
                    for (const auto& d : allDisplays) {
                        bool is_sel = (d.name == currentTarget);
                        if (ImGui::Selectable(d.name.c_str(), is_sel)) {
                            m_pConfig->setOption("targetHdrDisplay", d.name);
                            m_pConfig->savePerGame();
                            g_triggerSoftReload = true;
                        }
                        if (is_sel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::PopItemWidth();
                ImGui::Spacing();
            }

            // System detection + per-game toggle on one line
            const auto displayFormat = (m_pSwapchain && m_pSwapchain->displayEncoded)
                                           ? getDisplayEncoding(reinterpret_cast<uint64_t>(m_pSwapchain->surface))
                                           : std::nullopt;
            const HdrPeak autoPeak = displayFormat  ? resolveDisplayEncodedPeak(m_pConfig, *displayFormat, false)
                                     : m_pSwapchain ? resolveHdrPeak(
                                                          m_pConfig, reinterpret_cast<uint64_t>(m_pSwapchain->surface),
                                                          m_pSwapchain->monitorName, false)
                                                    : HdrPeak{};
            ImGui::TextDisabled("Display peak: %.0f nits (%s)", autoPeak.nits, hdrPeakSourceName(autoPeak.source));
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "The brightest level a game can use before it clips. It can differ from your display's data "
                    "sheet,\n"
                    "because the desktop scales HDR games with its SDR brightness setting.");
            }

            // Per-game calibration toggle
            const auto& calibParams = NitCalibrationEffect::getCalibrationParams();
            bool perGameCalib       = m_pConfig->hasPerGameOption(kPeakOverrideKey);
            for (const auto& p : calibParams) {
                if (m_pConfig->hasPerGameOption(p.key)) {
                    perGameCalib = true;
                    break;
                }
            }
            if (ImGui::Checkbox("Per-game calibration", &perGameCalib)) {
                if (perGameCalib) {
                    for (const auto& p : calibParams) {
                        std::string val;
                        if (p.key == kWhitePointKey) {
                            // A value from an older version stays, and so does the unit
                            val = m_pConfig->getOption<std::string>(
                                p.key, gameIsHDR ? doubleToConfigString(resolveWhiteNits(m_pConfig, true)) : "0");
                        } else if (p.type == ParamType::Float) {
                            auto defaultVal = static_cast<float>(p.defaultVal);
                            val = doubleToConfigString(m_pConfig->getOption<float>(p.key, defaultVal));
                        } else if (p.type == ParamType::Combo) {
                            val = m_pConfig->getOption<std::string>(
                                p.key, p.comboOptions.empty() ? "" : p.comboOptions[static_cast<int>(p.defaultVal)]);
                        } else if (p.type == ParamType::Bool) {
                            val = m_pConfig->getOption<bool>(p.key, p.defaultVal > 0.5) ? "true" : "false";
                        } else {
                            val = std::to_string(
                                static_cast<int>(m_pConfig->getOption<int>(p.key, static_cast<int>(p.defaultVal))));
                        }
                        m_pConfig->setOption(p.key, val);
                    }
                    m_pConfig->setOption(
                        kPeakOverrideKey, doubleToConfigString(m_pConfig->getOption<float>(kPeakOverrideKey, 0.0f)));
                } else {
                    for (const auto& p : calibParams) {
                        m_pConfig->removePerGameOption(p.key);
                    }
                    m_pConfig->removePerGameOption(kPeakOverrideKey);
                }
                m_pConfig->savePerGame();
                invalidateScopeTextures();
                g_triggerSoftReload = true;
            }

            ImGui::Spacing();

            if (isCalibrationActive) {
                drawHdrStatus(hdrStatus);
                drawTestSceneControl();
                ImGui::Spacing();
            }

            // Auto HDR only: a native HDR game brings its own highlights
            ImGui::BeginDisabled(gameIsHDR);
            drawAdaptiveSlider(
                "hdrHighlightStrength", "Highlight Expansion", "hdrHighlightStrength",
                AutoHdrAnalyzer::kHighlightStrength.defaultVal, AutoHdrAnalyzer::kHighlightStrength.minVal,
                AutoHdrAnalyzer::kHighlightStrength.maxVal, "%.2f",
                "How far bright tones of SDR games are pushed toward your display's peak brightness.\n"
                "Midtones keep their brightness.\n"
                "0.0 = off, 0.4 = subtle, 1.0 = pure white reaches the peak (default).\n"
                "White menus and subtitles get brighter too, lower it if they are too bright.",
                perGameCalib);
            drawHighlightNote(hdrStatus);
            ImGui::EndDisabled();

            // Adaptive Scene Analysis toggle
            {
                ImGui::PushID("hdrAdaptive");
                bool hdrAdaptive = m_pConfig->getOption<bool>("hdrAdaptive", true);
                if (ImGui::Checkbox("Adaptive Scene Analysis", &hdrAdaptive)) {
                    setConfigImmediate("hdrAdaptive", hdrAdaptive ? "true" : "false", perGameCalib);
                    invalidateScopeTextures();
                    g_triggerSoftReload = true;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                    ImGui::SetTooltip(
                        "Analyzes scene luminance per-frame to dynamically adjust HDR expansion.\n"
                        "Brightens dark scenes and eases highlights in very bright scenes to avoid glare.\n"
                        "Adds ~0.05ms GPU compute overhead.");
                }
                ImGui::PopID();
            }

            bool hdrAdaptive = m_pConfig->getOption<bool>("hdrAdaptive", true);
            if (hdrAdaptive) {
                ImGui::Indent(kIndentWidth);
                drawAdaptiveSlider(
                    "hdrAdaptiveSpeed", "Adaptation Speed", "hdrAdaptiveSpeed",
                    gameIsHDR ? AutoHdrAnalyzer::kNativeHdrSpeed : AutoHdrAnalyzer::kAdaptiveSpeed.defaultVal,
                    AutoHdrAnalyzer::kAdaptiveSpeed.minVal, AutoHdrAnalyzer::kAdaptiveSpeed.maxVal, "%.2f",
                    "How quickly the adaptation responds to scene changes.\n"
                    "0.05 = very slow (~20s, cinematic), 0.5 = moderate (~2s), 3.0 = fast (~0.3s),\n"
                    "15.0 = instant. Default: 4 in SDR games, 3 in HDR games.\n"
                    "Lower values prevent visible 'brightness pumping' but respond slower to scene transitions.",
                    perGameCalib);
                drawSpeedNote(hdrStatus);
                const char* eyeKey     = gameIsHDR ? "hdrEyeAdaptationNative" : "hdrEyeAdaptation";
                const float eyeDefault = gameIsHDR ? AutoHdrAnalyzer::nativeEyeAdaptationDefault(m_pConfig)
                                                   : AutoHdrAnalyzer::kEyeAdaptation.defaultVal;
                drawAdaptiveSlider(
                    eyeKey, "Eye Adaptation", eyeKey, eyeDefault, AutoHdrAnalyzer::kEyeAdaptation.minVal,
                    AutoHdrAnalyzer::kEyeAdaptation.maxVal, "%.2f",
                    gameIsHDR ? "Adjusts the exposure of the whole image like an eye, by up to 1 stop.\n"
                                "Glaring scenes are dimmed quickly, dark scenes brighten slowly, normal ones stay as "
                                "they are.\n"
                                "Turn it off if the game already does this itself.\n"
                                "0.0 = off, 1.0 = full. Default: 1 in Scene Analysis, 0 in Manual Calibration."
                              : "Adjusts the exposure of the whole image like an eye.\n"
                                "Glaring scenes are dimmed quickly, by up to 1.25 stops. Dark scenes brighten slowly, "
                                "by up to 2.\n"
                                "Takes the place of Peak Stability. 0.0 = off (default), 1.0 = full.",
                    perGameCalib);
                drawEyeNote(hdrStatus);
                if (m_pConfig->getOption<float>(eyeKey, eyeDefault) > 0.0f) {
                    drawAdaptiveSlider(
                        "hdrEyeAdaptationTime", "Time to Dark", "hdrEyeAdaptationTime",
                        AutoHdrAnalyzer::kEyeSeconds.defaultVal, AutoHdrAnalyzer::kEyeSeconds.minVal,
                        AutoHdrAnalyzer::kEyeSeconds.maxVal, "%.1f s",
                        "How long the eye takes to get used to the dark, most of it happens in this time.\n"
                        "Back from a glaring scene to a normal one takes a quarter of it. Default: 4 seconds.",
                        perGameCalib);
                    drawAdaptiveSlider(
                        "hdrEyeAdaptationBrightTime", "Time to Bright", "hdrEyeAdaptationBrightTime",
                        AutoHdrAnalyzer::kEyeBrightSeconds.defaultVal, AutoHdrAnalyzer::kEyeBrightSeconds.minVal,
                        AutoHdrAnalyzer::kEyeBrightSeconds.maxVal, "%.2f s",
                        "How long the eye takes to get used to a glaring scene. Longer lets it dazzle first.\n"
                        "Scenes that are less bright take up to five times as long.\n"
                        "Default: 0.3 seconds.",
                        perGameCalib);
                } else {
                    ImGui::BeginDisabled(gameIsHDR); // the highlights of a native HDR game are its own
                    drawAdaptiveSlider(
                        "hdrAdaptivePeakScale", "Peak Stability", "hdrAdaptivePeakScale",
                        AutoHdrAnalyzer::kAdaptivePeakScale.defaultVal, AutoHdrAnalyzer::kAdaptivePeakScale.minVal,
                        AutoHdrAnalyzer::kAdaptivePeakScale.maxVal, "%.2f",
                        "How steady highlights stay when the whole scene gets bright.\n"
                        "1.0 = always the full highlight brightness.\n"
                        "0.0 = highlights ease off in very bright scenes, which avoids glare. Default: 0.3.\n"
                        "Only for SDR games, and only in scenes that are bright on average.",
                        perGameCalib);
                    drawPeakStabilityNote(hdrStatus);
                    ImGui::EndDisabled();
                }
                drawAdaptiveSlider(
                    "hdrAdaptiveMidtoneRange", "Midtone Bias Range", "hdrAdaptiveMidtoneRange",
                    gameIsHDR ? AutoHdrAnalyzer::kNativeHdrMidtoneRange
                              : AutoHdrAnalyzer::kAdaptiveMidtoneRange.defaultVal,
                    AutoHdrAnalyzer::kAdaptiveMidtoneRange.minVal, AutoHdrAnalyzer::kAdaptiveMidtoneRange.maxVal,
                    "%.3f",
                    "Brightness lift of the whole image over your white point.\n"
                    "Normal and bright scenes get this much, dark scenes up to twice as much.\n"
                    "0.0 = off (fixed white point).\n"
                    "0.5 = +50%, up to +100% in dark scenes.\n"
                    "Default: 0.5 in SDR games, 0.2 in HDR games.\n"
                    "If that goes over the peak brightness, bright tones are lifted less to keep their detail.",
                    perGameCalib);
                drawMidtoneNote(hdrStatus);
                ImGui::Unindent(kIndentWidth);
            }

            ImGui::EndDisabled(); // Close general settings block
            ImGui::Spacing();

            // Peak brightness: detected, with a manual value for displays that report a wrong one
            ImGui::BeginDisabled(!isCalibrationActive);
            const float manualPeak = m_pConfig->getOption<float>(kPeakOverrideKey, 0.0f);
            bool automaticPeak     = manualPeak <= 0.0f;
            if (ImGui::Checkbox("Automatic peak brightness", &automaticPeak)) {
                // Manual starts at the detected value, so switching over changes nothing by itself
                setConfigImmediate(
                    kPeakOverrideKey,
                    automaticPeak ? "0" : doubleToConfigString(std::max(std::round(autoPeak.nits), kMinPeakNits)),
                    perGameCalib);
                g_triggerSoftReload = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                ImGui::SetTooltip(
                    "Uses the brightest level your display can show, and follows the window to other displays.\n"
                    "Turn it off only if your display reports a wrong value.");
            }
            if (!automaticPeak) {
                float val = manualPeak;
                ImGui::PushItemWidth(kSliderWidth);
                if (dragFloatWithArrowKeys(
                        "Peak Brightness (nits)", val, (2000.0f - kMinPeakNits) / kDragSpeedDivisor, kMinPeakNits,
                        kMaxPeakNits, 10.0f, "%.0f")) {
                    setConfigDebounced(kPeakOverrideKey, doubleToConfigString(val), perGameCalib);
                }
                ImGui::PopItemWidth();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                    ImGui::SetTooltip("Bright parts lose their detail if this is higher than your display can show.");
                }
            }
            ImGui::EndDisabled();
            ImGui::Spacing();

            // The roll off also works in "Scene Analysis" mode, the other settings are disabled there
            ImGui::BeginDisabled(!isCalibrationActive);

            // Only for SDR games, the white of an HDR game is unknown. Returns whether the white point is set manually.
            const auto drawAutomaticWhite = [&]() -> bool {
                const float automaticNits = automaticWhiteNits(false);
                bool automatic            = m_pConfig->getOption<float>(kWhitePointKey, 0.0f) <= 0.0f;
                if (ImGui::Checkbox("Automatic SDR white point", &automatic)) {
                    // Manual starts at the automatic value, so switching over changes nothing by itself
                    setConfigImmediate(kWhitePointKey, automatic ? "0" : whitePercentToConfig(100.0f), perGameCalib);
                    g_triggerSoftReload = true;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                    ImGui::SetTooltip(
                        "White in SDR games is as bright as white in your other windows.\n"
                        "Use the brightness settings of your desktop to change both.\n"
                        "Midtone Bias Range and Highlight Expansion add to it.");
                }
                if (automatic) {
                    ImGui::TextDisabled("SDR white: %.0f nits (matches the desktop)", automaticNits);
                    ImGui::Spacing();
                    return false;
                }
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.9f, 0.6f, 0.2f, 1.0f));
                ImGui::TextWrapped(
                    "Manual white point: %.0f nits (automatic: %.0f). Calibrating HDR in your desktop's display "
                    "settings may be the better option: it applies to all games and automatic follows it.",
                    resolveWhiteNits(m_pConfig, false), automaticNits);
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "On KDE Plasma: the HDR calibration in the display settings.\n"
                        "Restart the game afterwards and turn the automatic white point on.");
                }
                return true;
            };

            // SDR games: relative to the desktop. A value in nits from the config is shown as the percentage it amounts to.
            const auto drawWhitePercent = [&](const EffectParamDesc& p) {
                ImGui::PushID(p.key.c_str());
                float percent = resolveWhiteNits(m_pConfig, false) / automaticWhiteNits(false) * 100.0f;
                ImGui::PushItemWidth(kSliderWidth);
                if (dragFloatWithArrowKeys(
                        "SDR White Point", percent, (kMaxWhitePercent - kMinWhitePercent) / kDragSpeedDivisor,
                        kMinWhitePercent, kMaxWhitePercent, 1.0f, "%.0f%% of desktop white")) {
                    setHdrTuning(p.key, whitePercentToConfig(percent), perGameCalib);
                }
                ImGui::PopItemWidth();
                if (ImGui::BeginPopupContextItem()) {
                    if (ImGui::MenuItem("Reset to Default")) {
                        resetParamToConfig(p, perGameCalib);
                        invalidateScopeTextures();
                        g_triggerSoftReload = true;
                    }
                    ImGui::EndPopup();
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                    ImGui::SetTooltip(
                        "Brightness of plain white, 100%% = as bright as white in your other windows.\n"
                        "It keeps following the brightness and the HDR calibration of your desktop.\n"
                        "Midtone Bias Range and Highlight Expansion add to it.");
                }
                ImGui::Spacing();
                ImGui::PopID();
            };

            // Render calibration params from the declarative params
            for (const auto& p : calibParams) {
                if (p.key == "hdrToneMapper" && gameIsHDR) continue;        // converts SDR games only
                if (p.key == "hdrHighlightRollOff" && !gameIsHDR) continue; // native HDR games only
                const bool isWhitePoint = p.key == kWhitePointKey;
                if (isWhitePoint && !gameIsHDR && !drawAutomaticWhite()) continue;
                if (isWhitePoint && !gameIsHDR) {
                    drawWhitePercent(p);
                    continue;
                }
                ImGui::BeginDisabled(!showManualSliders && p.key != "hdrHighlightRollOff");
                ImGui::PushID(p.key.c_str());
                bool changed = false;
                switch (p.type) {
                    case ParamType::Combo: {
                        auto strVal    = m_pConfig->getOption<std::string>(p.key, "");
                        int currentIdx = 0;
                        for (size_t ci = 0; ci < p.comboOptions.size(); ci++) {
                            if (p.comboOptions[ci] == strVal) {
                                currentIdx = static_cast<int>(ci);
                                break;
                            }
                        }
                        if (strVal.empty()) currentIdx = static_cast<int>(p.defaultVal);

                        ImGui::PushItemWidth(kSliderWidth);
                        if (ImGui::BeginCombo(p.label.c_str(), p.comboOptions[currentIdx].c_str())) {
                            for (size_t ci = 0; ci < p.comboOptions.size(); ci++) {
                                bool is_sel = (std::cmp_equal(currentIdx, ci));
                                if (ImGui::Selectable(p.comboOptions[ci].c_str(), is_sel)) {
                                    currentIdx = static_cast<int>(ci);
                                    changed    = true;
                                }
                                if (is_sel) ImGui::SetItemDefaultFocus();
                            }
                            ImGui::EndCombo();
                        }
                        ImGui::PopItemWidth();

                        if (changed) {
                            std::string modeStr = p.comboOptions[currentIdx];
                            setConfigImmediate(p.key, modeStr, perGameCalib);
                            invalidateScopeTextures();
                            g_triggerSoftReload = true;
                        }
                        break;
                    }
                    case ParamType::Float: {
                        auto val = isWhitePoint ? resolveWhiteNits(m_pConfig, true)
                                                : m_pConfig->getOption<float>(p.key, static_cast<float>(p.defaultVal));
                        float step      = (p.step > 0) ? static_cast<float>(p.step) : 1.0f;
                        auto maxVal     = static_cast<float>(p.maxVal);
                        auto range      = maxVal - static_cast<float>(p.minVal);
                        float dragSpeed = range / kDragSpeedDivisor;

                        ImGui::PushItemWidth(kSliderWidth);
                        changed = dragFloatWithArrowKeys(
                            p.label.c_str(), val, dragSpeed, static_cast<float>(p.minVal), maxVal, step, "%.0f");
                        ImGui::PopItemWidth();

                        if (changed) {
                            if (isWhitePoint)
                                setHdrTuning(p.key, doubleToConfigString(val), perGameCalib);
                            else
                                setConfigDebounced(p.key, doubleToConfigString(val), perGameCalib);
                        }
                        break;
                    }
                    default: break;
                }

                // Right click context menu for reset
                if (ImGui::BeginPopupContextItem()) {
                    if (ImGui::MenuItem("Reset to Default")) {
                        resetParamToConfig(p, perGameCalib);
                        invalidateScopeTextures();
                        g_triggerSoftReload = true;
                    }
                    ImGui::EndPopup();
                }

                // Tooltip
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup) && !p.tooltip.empty()) {
                    ImGui::SetTooltip("%s", p.tooltip.c_str());
                }
                if (p.key == "hdrHighlightRollOff") drawRollOffNote(hdrStatus);

                ImGui::Spacing();
                ImGui::PopID();
                ImGui::EndDisabled();
            }

            ImGui::EndDisabled(); // Close isCalibrationActive
        }

        ImGui::Spacing();

        // 5- HDR Metadata Debug Tool
        if (ImGui::CollapsingHeader("HDR Metadata Debug Tool", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextWrapped(
                "Overrides the game image with a test pattern and forces custom HDR metadata. "
                "Use this to verify if your display's internal tone mapper and local dimming "
                "are actually reacting to the metadata sent by vkBasalt.");
            ImGui::Spacing();

            bool hdrPipelineActive =
                m_pSwapchain
                && (m_pSwapchain->autoHdrActive
                    || (gameIsHDR && m_pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough") != "off"));

            if (!hdrPipelineActive) {
                ImGui::TextColored(
                    ImVec4(0.9f, 0.6f, 0.2f, 1.0f),
                    "Debug tool requires active HDR pipeline (Auto HDR or HDR Calibration).");
            }

            ImGui::BeginDisabled(!hdrPipelineActive);
            bool debugActive = g_hdrDebugToolActive.load();
            if (ImGui::Checkbox("Enable Debug Tool (Replaces Game Image)", &debugActive)) {
                g_hdrDebugToolActive.store(debugActive);
                g_triggerSoftReload = true;
            }
            ImGui::EndDisabled();

            if (debugActive) {
                ImGui::Indent(kIndentWidth);

                const char* patternNames[] = {
                    "10%% APL Window (Defeats ABL)", "Flat 100%% (Max Brightness)", "Flat 5%% (Dark)"};
                int pattern = HdrDebugEffect::s_patternType.load();
                if (ImGui::BeginCombo("Test Pattern", patternNames[pattern])) {
                    for (int i = 0; i < 3; i++) {
                        bool is_sel = (pattern == i);
                        if (ImGui::Selectable(patternNames[i], is_sel)) {
                            HdrDebugEffect::s_patternType.store(i);
                        }
                        if (is_sel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }

                ImGui::PushItemWidth(kSliderWidth);
                float peak = HdrDebugEffect::s_debugPeakNits.load();
                if (ImGui::SliderFloat("MaxCLL (Peak Nits)", &peak, 100.0f, 4000.0f, "%.0f nits"))
                    HdrDebugEffect::s_debugPeakNits.store(peak);

                float white = HdrDebugEffect::s_debugWhiteNits.load();
                if (ImGui::SliderFloat("MaxFALL (Avg Nits)", &white, 50.0f, 1000.0f, "%.0f nits"))
                    HdrDebugEffect::s_debugWhiteNits.store(white);

                float win = HdrDebugEffect::s_windowSize.load();
                if (ImGui::SliderFloat("Window Area", &win, 0.01f, 1.0f, "%.2f"))
                    HdrDebugEffect::s_windowSize.store(win);
                ImGui::PopItemWidth();

                ImGui::Spacing();
                ImGui::TextDisabled("Move the Peak Nits slider while watching the screen.");
                ImGui::TextDisabled("If the brightness/contrast of the pattern changes,");
                ImGui::TextDisabled("your display is reading and applying the metadata.");

                ImGui::Unindent(kIndentWidth);
            }
        }

        ImGui::Spacing();
        // 6 - Scopes
        if (ImGui::CollapsingHeader("Scopes", ImGuiTreeNodeFlags_DefaultOpen)) {
            FrameAnalyzer* analyzer = nullptr;
            if (m_pSwapchain) {
                for (auto& pass : m_pSwapchain->computePasses) {
                    if (pass->asFrameAnalyzer()) {
                        analyzer = pass->asFrameAnalyzer();
                        break;
                    }
                }
            }

            // Re-enable on every entry unless the user explicitly turned scopes off. Guarding on !g_frameAnalyzerRequested would skip re-enabling
            // after a tab switch disabled the analyzer, leaving the checkbox unchecked and the heartbeat stale while the tab is on screen.
            if (!g_scopesUserDisabled.load()) {
                g_frameAnalyzerRequested.store(true);
                if (analyzer && !analyzer->isEnabled()) {
                    analyzer->setEnabled(true);
                }
            }

            // Read current state: prefer analyzer's live state if it exists, otherwise use the global flag.
            bool scopesEnabledCfg = analyzer ? analyzer->isEnabled() : g_frameAnalyzerRequested.load();

            if (ImGui::Checkbox("Enable Scopes (GPU)", &scopesEnabledCfg)) {
                g_scopesUserDisabled.store(!scopesEnabledCfg);
                g_frameAnalyzerRequested.store(scopesEnabledCfg);
                if (analyzer) {
                    analyzer->setEnabled(scopesEnabledCfg);
                }
                g_triggerSoftReload = true;
            }

            // Heartbeat: while this tab is on screen with scopes enabled, mark scopes as actively viewed to keep the fake pool alive.
            // When the tab closes the record goes stale and passthrough is allowed to reclaim the pool (see scopesActivelyViewed()).
            if (scopesEnabledCfg) {
                g_scopesLastViewedFrame.store(
                    g_globalFrameCounter.load(std::memory_order_relaxed), std::memory_order_relaxed);
            }

            // Repopulate: if scopes are enabled but the analyzer doesn't exist (passthrough, or a rebuild just cleared it), force a rebuild
            // so the fake pool and FrameAnalyzer come back. Guarded by forceSwapchainRebuild so we don't re-trigger while a rebuild is already in flight.
            if (m_pSwapchain && !analyzer && scopesEnabledCfg && !m_pSwapchain->forceSwapchainRebuild) {
                g_triggerSoftReload = true;
            }

            if (analyzer && scopesEnabledCfg) {
                // Register textures again if the FrameAnalyzer was recreated (swapchain rebuild, soft reload, etc.)
                if (!m_scopeTexturesRegistered || reinterpret_cast<void*>(analyzer) != m_lastAnalyzerPtr) {
                    if (m_scopeTexturesRegistered) {
                        ImGui_ImplVulkan_RemoveTexture((VkDescriptorSet) static_cast<uintptr_t>(m_scopeTextureIDs[0]));
                        ImGui_ImplVulkan_RemoveTexture((VkDescriptorSet) static_cast<uintptr_t>(m_scopeTextureIDs[1]));
                        ImGui_ImplVulkan_RemoveTexture((VkDescriptorSet) static_cast<uintptr_t>(m_scopeTextureIDs[2]));
                    }
                    m_scopeTextureIDs[0] = (ImTextureID) ImGui_ImplVulkan_AddTexture(
                        analyzer->getScopeSampler(), analyzer->getScopeImageView(FrameAnalyzer::HISTOGRAM),
                        VK_IMAGE_LAYOUT_GENERAL);
                    m_scopeTextureIDs[1] = (ImTextureID) ImGui_ImplVulkan_AddTexture(
                        analyzer->getScopeSampler(), analyzer->getScopeImageView(FrameAnalyzer::WAVEFORM),
                        VK_IMAGE_LAYOUT_GENERAL);
                    m_scopeTextureIDs[2] = (ImTextureID) ImGui_ImplVulkan_AddTexture(
                        analyzer->getScopeSampler(), analyzer->getScopeImageView(FrameAnalyzer::VECTORSCOPE),
                        VK_IMAGE_LAYOUT_GENERAL);
                    m_scopeTexturesRegistered = true;
                    m_lastAnalyzerPtr         = reinterpret_cast<void*>(analyzer);
                }

                float windowW = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x * 2.0f;
                float imgSize = (windowW - ImGui::GetStyle().ItemSpacing.x) / 2.0f;
                imgSize       = std::min(imgSize, kScopeMaxSize);
                if (imgSize < kScopeMinSize) imgSize = kScopeFallbackSize;

                // Row 1: Histogram | Waveform
                ImGui::Text("Histogram (Brightness Distribution)");
                ImGui::Image(m_scopeTextureIDs[0], ImVec2(imgSize, imgSize));
                ImGui::SameLine();

                ImGui::BeginGroup();
                ImGui::Text("Waveform (Luma vs Position)");
                ImGui::Image(m_scopeTextureIDs[1], ImVec2(imgSize, imgSize));
                ImGui::EndGroup();

                // Row 2: Vectorscope | Info
                ImGui::Text("Vectorscope (Chroma Distribution)");
                ImGui::Image(m_scopeTextureIDs[2], ImVec2(imgSize, imgSize));
                ImGui::SameLine();

                ImGui::BeginGroup();
                ImGui::Text("Reference");
                ImGui::TextDisabled("Center = neutral gray");
                ImGui::TextDisabled("Outward = saturation");
                ImGui::TextDisabled("Clockwise = hue shift");
                ImGui::EndGroup();
            } else if (!analyzer && scopesEnabledCfg) {
                ImGui::TextDisabled("Frame Analyzer initializing... (wait one frame)");
            } else if (!scopesEnabledCfg) {
                ImGui::TextDisabled("Enable scopes above to view waveform, histogram, and vectorscope.");
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled(
            "Calibration applies live, Auto HDR toggles requires swapchain rebuild (Apply HDR Changes).");
    }
} // namespace vkBasalt
