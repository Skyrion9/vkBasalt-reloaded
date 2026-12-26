#include "imgui_overlay.hpp"
#include "imgui_widgets.hpp"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <iterator>
#include <string>
#include <utility>

#include "auto_hdr_analyzer.hpp"
#include "config.hpp"
#include "display_info.hpp"
#include "effect_hdr_debug.hpp"
#include "effect_nit_calibration.hpp"
#include "format.hpp"
#include "hdr_detect.hpp"
#include "imgui_hdr_status.hpp"
#include "layer_globals.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "test_hooks.hpp"
#include "test_scene.hpp"

namespace vkBasalt
{
    namespace
    {
        // Range of the SDR white point slider, in percent of the automatic white point
        constexpr float kMinWhitePercent = 50.0f;
        constexpr float kMaxWhitePercent = 200.0f;

        constexpr ImVec4 kOnColor{0.3f, 0.9f, 0.4f, 1.0f};
        constexpr ImVec4 kWarnColor{0.9f, 0.6f, 0.2f, 1.0f};

        void tooltip(const char* text, ImGuiHoveredFlags flags = ImGuiHoveredFlags_AllowWhenBlockedByPopup)
        {
            if (ImGui::IsItemHovered(flags)) ImGui::SetTooltip("%s", text);
        }
    } // namespace

    void ImGuiOverlay::drawAutoHdrTab()
    {
        if (!m_pSwapchain) {
            ImGui::TextDisabled("No active swapchain.");
            return;
        }

        const std::string mode = m_pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
        HdrTab tab;
        tab.gameIsHdr =
            getColorSpaceMode(m_pSwapchain->sourceFormat, m_pSwapchain->sourceColorSpace) != ColorSpaceMode::SDR_SRGB;
        tab.autoHdrActive     = m_pSwapchain->autoHdrActive;
        tab.manualCalibration = tab.gameIsHdr && mode == "manual";
        tab.active            = tab.autoHdrActive || (tab.gameIsHdr && mode != "off");

        // After a rebuild the first measurement takes a few frames. Showing the last values until then keeps the layout still.
        const HdrStatus measured = currentHdrStatus();
        if (measured.ready || !tab.active) m_lastHdrStatus = measured;
        tab.status = m_lastHdrStatus;

        drawHdrHeader(tab);

        // Test pattern, graphs and sliders belong together: change one, watch the other. So only the settings scroll.
        drawScopes();
        drawHdrMonitor(tab);
        ImGui::Spacing();

        // In a small window everything scrolls instead
        const float settingsHeight =
            std::max(ImGui::GetContentRegionAvail().y, ImGui::GetFrameHeightWithSpacing() * 8.0f);
        if (ImGui::BeginChild("##hdr_settings", ImVec2(0.0f, settingsHeight))) {
            const auto beginSection = [](const char* label, bool open) {
                if (testClosesSection(label)) ImGui::SetNextItemOpen(false);
                const bool isOpen = ImGui::CollapsingHeader(label, open ? ImGuiTreeNodeFlags_DefaultOpen : 0);
                logTestWidget(label);
                logTestText(label, isOpen ? "open" : "closed");
                return isOpen;
            };
            ImGui::BeginDisabled(!tab.active);
            if (beginSection("Brightness", true)) drawHdrBrightness(tab);
            if (beginSection("Adaptation to the scene", true)) drawHdrAdaptation(tab);
            ImGui::EndDisabled();
            if (beginSection("HDR metadata test", false)) drawHdrMetadataTest(tab);
        }
        ImGui::EndChild();
    }

    // What the game is, the switch that matters for it, and what replaces the image
    void ImGuiOverlay::drawHdrHeader(HdrTab& tab)
    {
        const std::string mode = m_pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
        ImGui::AlignTextToFramePadding();
        if (tab.gameIsHdr) {
            ImGui::TextColored(tab.active ? kOnColor : kWarnColor, "HDR game");
            ImGui::SameLine();
            int modeIdx             = (mode == "manual") ? 1 : (mode == "off" ? 2 : 0);
            const char* modeNames[] = {"Scene Analysis", "Manual Calibration", "Off"};
            ImGui::PushItemWidth(kSliderWidth);
            if (ImGui::BeginCombo("Mode", modeNames[modeIdx])) {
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
        } else {
            ImGui::TextColored(
                tab.autoHdrActive ? kOnColor : kWarnColor, tab.autoHdrActive ? "SDR game, shown in HDR" : "SDR game");
            ImGui::SameLine();
            const bool forceHdrPgo = std::getenv("VKBASALT_FORCE_HDR_PGO") != nullptr;
            bool autoHdr           = forceHdrPgo || m_pConfig->getOption<bool>("autoHdr", true);
            ImGui::BeginDisabled(!m_pSwapchain->autoHdrSupported);
            if (ImGui::Checkbox("Auto HDR", &autoHdr)) {
                m_pConfig->setOption("autoHdr", autoHdr ? "on" : "off");
                m_pConfig->savePerGame();
                invalidateScopeTextures();
                m_pSwapchain->forceSwapchainRebuild = true;
            }
            logTestWidget("Auto HDR");
            ImGui::EndDisabled();
            if (!m_pSwapchain->autoHdrSupported)
                tooltip(
                    "Disabled: HDR output needs a native Wayland surface (not X11/Xwayland)\n"
                    "and driver support for HDR swapchains.",
                    ImGuiHoveredFlags_AllowWhenDisabled);
            else if (autoHdr && !m_pSwapchain->autoHdrWanted) {
                ImGui::SameLine();
                ImGui::TextColored(kWarnColor, "(waits for an HDR display)");
                tooltip(
                    "This monitor is in SDR mode, so the game is shown as it is.\n"
                    "Auto HDR starts when the game is on a monitor with HDR turned on in the desktop's settings.");
            }
            if (forceHdrPgo) {
                ImGui::SameLine();
                ImGui::TextColored(kWarnColor, "(PGO Forced)");
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!tab.active);
        drawHdrPerGameSwitch(tab);
        ImGui::EndDisabled();

        if (tab.manualCalibration && g_manualCalibrationPaused.load())
            ImGui::TextColored(kWarnColor, "Manual Calibration paused by the AutoHDR key (showing game HDR)");

        // Both patterns stay on when the overlay is closed
        ImGui::BeginDisabled(!tab.active);
        drawTestSceneControl();
        ImGui::EndDisabled();
        if (g_hdrDebugToolActive.load() || g_testScene.load() != TestSceneOff) {
            ImGui::SameLine();
            if (ImGui::Button("Back to the game")) {
                g_hdrDebugToolActive.store(false);
                g_testScene.store(TestSceneOff);
                g_triggerSoftReload = true;
            }
            logTestWidget("Back to the game");
        }
        ImGui::Spacing();
    }

    void ImGuiOverlay::drawHdrPerGameSwitch(HdrTab& tab)
    {
        const auto& calibParams = NitCalibrationEffect::getCalibrationParams();
        tab.perGame             = m_pConfig->hasPerGameOption(kPeakOverrideKey);
        for (const auto& p : calibParams) {
            if (m_pConfig->hasPerGameOption(p.key)) {
                tab.perGame = true;
                break;
            }
        }
        if (ImGui::Checkbox("Settings only for this game", &tab.perGame)) {
            if (tab.perGame) {
                for (const auto& p : calibParams) {
                    std::string val;
                    if (p.key == kWhitePointKey) {
                        // A value from an older version stays, and so does the unit
                        val = m_pConfig->getOption<std::string>(
                            p.key, tab.gameIsHdr ? doubleToConfigString(resolveWhiteNits(m_pConfig, true)) : "0");
                    } else if (p.type == ParamType::Float) {
                        auto defaultVal = static_cast<float>(p.defaultVal);
                        val             = doubleToConfigString(m_pConfig->getOption<float>(p.key, defaultVal));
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
        logTestWidget("Settings only for this game");
        tooltip(
            "On: the settings of this tab are saved for this game only.\n"
            "Off: they apply to all games without settings of their own.",
            ImGuiHoveredFlags_AllowWhenDisabled);
    }

    void ImGuiOverlay::drawHdrBrightness(const HdrTab& tab)
    {
        for (const auto& p : NitCalibrationEffect::getCalibrationParams())
            if (p.key == kWhitePointKey) tab.gameIsHdr ? drawHdrParam(p, tab) : drawSdrWhite(p, tab.perGame);

        const bool adaptive = m_pConfig->getOption<bool>("hdrAdaptive", true);
        ImGui::BeginDisabled(!adaptive || (tab.gameIsHdr && !tab.manualCalibration));
        drawAdaptiveSlider(
            "hdrAdaptiveMidtoneRange", "Midtone Bias Range", "hdrAdaptiveMidtoneRange",
            tab.gameIsHdr ? AutoHdrAnalyzer::kNativeHdrMidtoneRange : AutoHdrAnalyzer::kAdaptiveMidtoneRange.defaultVal,
            AutoHdrAnalyzer::kAdaptiveMidtoneRange.minVal, AutoHdrAnalyzer::kAdaptiveMidtoneRange.maxVal, "%.3f",
            "Brightness lift of the whole image over your white point.\n"
            "Normal and bright scenes get this much, dark scenes up to twice as much.\n"
            "0.0 = off (fixed white point).\n"
            "0.5 = +50%, up to +100% in dark scenes.\n"
            "Default: 0.5 in SDR games, 0.2 in HDR games.\n"
            "If that goes over the peak brightness, bright tones are lifted less to keep their detail.",
            tab.perGame);
        if (adaptive)
            drawMidtoneNote(tab.status);
        else
            sliderNote("Midtone Bias Range", "needs Adaptive Scene Analysis");
        ImGui::EndDisabled();

        if (!tab.gameIsHdr) { // a native HDR game brings its own highlights
            drawAdaptiveSlider(
                "hdrHighlightStrength", "Highlight Expansion", "hdrHighlightStrength",
                AutoHdrAnalyzer::kHighlightStrength.defaultVal, AutoHdrAnalyzer::kHighlightStrength.minVal,
                AutoHdrAnalyzer::kHighlightStrength.maxVal, "%.2f",
                "How far bright tones of SDR games are pushed toward your display's peak brightness.\n"
                "Midtones keep their brightness.\n"
                "0.0 = off, 0.4 = subtle, 1.0 = pure white reaches the peak (default).\n"
                "White menus and subtitles get brighter too, lower it if they are too bright.",
                tab.perGame);
            drawHighlightNote(tab.status);
        }
        for (const auto& p : NitCalibrationEffect::getCalibrationParams())
            if (p.key != kWhitePointKey) drawHdrParam(p, tab);
    }

    void ImGuiOverlay::drawHdrAdaptation(const HdrTab& tab)
    {
        bool adaptive = m_pConfig->getOption<bool>("hdrAdaptive", true);
        if (ImGui::Checkbox("Adaptive Scene Analysis", &adaptive)) {
            setConfigImmediate("hdrAdaptive", adaptive ? "true" : "false", tab.perGame);
            invalidateScopeTextures();
            g_triggerSoftReload = true;
        }
        tooltip(
            "Measures the brightness of the scene in every frame. All settings below and Midtone Bias Range need it.\n"
            "Costs about 0.05 ms of GPU time.");
        if (!adaptive) return;

        ImGui::Indent(kIndentWidth);
        const char* eyeKey     = tab.gameIsHdr ? "hdrEyeAdaptationNative" : "hdrEyeAdaptation";
        const float eyeDefault = tab.gameIsHdr ? AutoHdrAnalyzer::nativeEyeAdaptationDefault(m_pConfig)
                                               : AutoHdrAnalyzer::kEyeAdaptation.defaultVal;
        drawAdaptiveSlider(
            eyeKey, "Eye Adaptation", eyeKey, eyeDefault, AutoHdrAnalyzer::kEyeAdaptation.minVal,
            AutoHdrAnalyzer::kEyeAdaptation.maxVal, "%.2f",
            tab.gameIsHdr ? "Adjusts the exposure of the whole image like an eye, by up to 1 stop.\n"
                            "Glaring scenes are dimmed quickly, dark scenes brighten slowly, normal ones stay as "
                            "they are.\n"
                            "Turn it off if the game already does this itself.\n"
                            "0.0 = off, 1.0 = full. Default: 1 in Scene Analysis, 0 in Manual Calibration."
                          : "Adjusts the exposure of the whole image like an eye.\n"
                            "Glaring scenes are dimmed quickly, by up to 1.25 stops. Dark scenes brighten slowly, "
                            "by up to 2.\n"
                            "Takes the place of Peak Stability. 0.0 = off, 1.0 = full (default).",
            tab.perGame);
        drawEyeNote(tab.status);
        if (m_pConfig->getOption<float>(eyeKey, eyeDefault) > 0.0f) {
            drawAdaptiveSlider(
                "hdrEyeAdaptationTime", "Time to Dark", "hdrEyeAdaptationTime", AutoHdrAnalyzer::kEyeSeconds.defaultVal,
                AutoHdrAnalyzer::kEyeSeconds.minVal, AutoHdrAnalyzer::kEyeSeconds.maxVal, "%.1f s",
                "How long the eye takes to get used to the dark, most of it happens in this time.\n"
                "Back from a glaring scene to a normal one takes a quarter of it. Default: 4 seconds.",
                tab.perGame);
            drawAdaptiveSlider(
                "hdrEyeAdaptationBrightTime", "Time to Bright", "hdrEyeAdaptationBrightTime",
                AutoHdrAnalyzer::kEyeBrightSeconds.defaultVal, AutoHdrAnalyzer::kEyeBrightSeconds.minVal,
                AutoHdrAnalyzer::kEyeBrightSeconds.maxVal, "%.2f s",
                "How long the eye takes to get used to a glaring scene. Longer lets it dazzle first.\n"
                "Scenes that are less bright take up to five times as long.\n"
                "Default: 0.3 seconds.",
                tab.perGame);
        } else if (!tab.gameIsHdr) { // the highlights of a native HDR game are its own
            drawAdaptiveSlider(
                "hdrAdaptivePeakScale", "Peak Stability", "hdrAdaptivePeakScale",
                AutoHdrAnalyzer::kAdaptivePeakScale.defaultVal, AutoHdrAnalyzer::kAdaptivePeakScale.minVal,
                AutoHdrAnalyzer::kAdaptivePeakScale.maxVal, "%.2f",
                "How steady highlights stay when the whole scene gets bright.\n"
                "1.0 = always the full highlight brightness.\n"
                "0.0 = highlights ease off in very bright scenes, which avoids glare. Default: 0.3.\n"
                "Only for SDR games, and only in scenes that are bright on average.",
                tab.perGame);
            drawPeakStabilityNote(tab.status);
        }
        drawAdaptiveSlider(
            "hdrAdaptiveSpeed", "Adaptation Speed", "hdrAdaptiveSpeed",
            tab.gameIsHdr ? AutoHdrAnalyzer::kNativeHdrSpeed : AutoHdrAnalyzer::kAdaptiveSpeed.defaultVal,
            AutoHdrAnalyzer::kAdaptiveSpeed.minVal, AutoHdrAnalyzer::kAdaptiveSpeed.maxVal, "%.2f",
            "How quickly the adaptation responds to scene changes.\n"
            "0.05 = very slow (~20s, cinematic), 0.5 = moderate (~2s), 3.0 = fast (~0.3s),\n"
            "15.0 = instant. Default: 4 in SDR games, 3 in HDR games.\n"
            "Lower values prevent visible 'brightness pumping' but respond slower to scene transitions.",
            tab.perGame);
        drawSpeedNote(tab.status);
        ImGui::Unindent(kIndentWidth);
    }

    // SDR games: relative to the desktop. A value in nits from the config is shown as the percentage it amounts to.
    void ImGuiOverlay::drawSdrWhite(const EffectParamDesc& p, bool perGame)
    {
        const float automaticNits = automaticWhiteNits(false);
        bool automatic            = m_pConfig->getOption<float>(kWhitePointKey, 0.0f) <= 0.0f;
        if (ImGui::Checkbox("Automatic SDR white point", &automatic)) {
            // Manual starts at the automatic value, so switching over changes nothing by itself
            setConfigImmediate(kWhitePointKey, automatic ? "0" : whitePercentToConfig(100.0f), perGame);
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
            return;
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

        ImGui::PushID(p.key.c_str());
        float percent = resolveWhiteNits(m_pConfig, false) / automaticWhiteNits(false) * 100.0f;
        ImGui::PushItemWidth(kSliderWidth);
        if (dragFloatWithArrowKeys(
                "SDR White Point", percent, (kMaxWhitePercent - kMinWhitePercent) / kDragSpeedDivisor, kMinWhitePercent,
                kMaxWhitePercent, 1.0f, "%.0f%% of desktop white")) {
            setHdrTuning(p.key, whitePercentToConfig(percent), perGame);
        }
        ImGui::PopItemWidth();
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("Reset to Default")) {
                resetParamToConfig(p, perGame);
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
    }

    // One of the declarative calibration params, if it applies to this game
    void ImGuiOverlay::drawHdrParam(const EffectParamDesc& p, const HdrTab& tab)
    {
        if (p.key == "hdrToneMapper" && tab.gameIsHdr) return;        // converts SDR games only
        if (p.key == "hdrHighlightRollOff" && !tab.gameIsHdr) return; // native HDR games only
        const bool isWhitePoint = p.key == kWhitePointKey;
        // Only Manual Calibration changes the brightness of a native HDR game, the roll off works in both modes
        ImGui::BeginDisabled(tab.gameIsHdr && !tab.manualCalibration && p.key != "hdrHighlightRollOff");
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
                    setConfigImmediate(p.key, modeStr, tab.perGame);
                    invalidateScopeTextures();
                    g_triggerSoftReload = true;
                }
                break;
            }
            case ParamType::Float: {
                auto val        = isWhitePoint ? resolveWhiteNits(m_pConfig, true)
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
                        setHdrTuning(p.key, doubleToConfigString(val), tab.perGame);
                    else
                        setConfigDebounced(p.key, doubleToConfigString(val), tab.perGame);
                }
                break;
            }
            default: break;
        }

        // Right click context menu for reset
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("Reset to Default")) {
                resetParamToConfig(p, tab.perGame);
                invalidateScopeTextures();
                g_triggerSoftReload = true;
            }
            ImGui::EndPopup();
        }

        // Tooltip
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup) && !p.tooltip.empty()) {
            ImGui::SetTooltip("%s", p.tooltip.c_str());
        }
        if (p.key == "hdrHighlightRollOff") drawRollOffNote(tab.status);
        ImGui::PopID();
        ImGui::EndDisabled();
    }

    void ImGuiOverlay::drawPeakBrightness(const HdrTab& tab)
    {
        const auto surface     = reinterpret_cast<uint64_t>(m_pSwapchain->surface);
        const auto encoding    = m_pSwapchain->displayEncoded ? getDisplayEncoding(surface) : std::nullopt;
        const HdrPeak autoPeak = encoding ? resolveDisplayEncodedPeak(m_pConfig, *encoding, false)
                                          : resolveHdrPeak(m_pConfig, surface, m_pSwapchain->monitorName, false);
        if (const auto shown = encoding ? encoding : getSurfaceLuminance(surface)) {
            char text[96];
            std::snprintf(
                text, sizeof(text), "Display: %.0f nits, desktop white %.0f nits", shown->targetPeak,
                shown->referenceWhite);
            ImGui::TextUnformatted(text);
            logTestText("Display levels", text);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("What the desktop reports. Its brightness setting changes the white, not the peak.");
        }
        ImGui::Text("Peak for games: %.0f nits (%s)", autoPeak.nits, hdrPeakSourceName(autoPeak.source));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "The brightest level a game can use before it clips, in the game's own nits.\n"
                "The desktop dims HDR games together with its white. So the darker the desktop, the more\n"
                "room there is above white, and the higher this number. It is not the real brightness\n"
                "of your display.");
        }

        if (tab.autoHdrActive && m_pSwapchain->hdrPeak.nits < autoPeak.nits * 0.98f
            && m_pSwapchain->hdrPeak.source != HdrPeak::Source::Override) {
            ImGui::Text("Whites up to: %.0f nits", m_pSwapchain->hdrPeak.nits);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "The brightest level Auto HDR uses. It is between the desktop's white and the display's peak,\n"
                    "so the game gets darker and brighter with the desktop's brightness setting.");
            }
        }

        ImGui::BeginDisabled(!tab.active);
        const float manualPeak = m_pConfig->getOption<float>(kPeakOverrideKey, 0.0f);
        bool automaticPeak     = manualPeak <= 0.0f;
        if (ImGui::Checkbox("Automatic peak brightness", &automaticPeak)) {
            // Manual starts at the detected value, so switching over changes nothing by itself
            setConfigImmediate(
                kPeakOverrideKey,
                automaticPeak ? "0" : doubleToConfigString(std::max(std::round(autoPeak.nits), kMinPeakNits)),
                tab.perGame);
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
                    "Peak (nits)", val, (2000.0f - kMinPeakNits) / kDragSpeedDivisor, kMinPeakNits, kMaxPeakNits, 10.0f,
                    "%.0f")) {
                setConfigDebounced(kPeakOverrideKey, doubleToConfigString(val), tab.perGame);
            }
            ImGui::PopItemWidth();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) {
                ImGui::SetTooltip("Bright parts lose their detail if this is higher than your display can show.");
            }
        }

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
        ImGui::EndDisabled();
    }

    // What happens to the image on the left, what the display and the signal are on the right
    void ImGuiOverlay::drawHdrMonitor(const HdrTab& tab)
    {
        const bool sideBySide = ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize("0").x * 105.0f;
        if (!sideBySide) {
            if (tab.active) drawHdrStatus(tab.status);
            drawHdrDisplay(tab);
            return;
        }
        if (!ImGui::BeginTable("##hdr_monitor", 2, ImGuiTableFlags_BordersInnerV)) return;
        ImGui::TableSetupColumn("image", ImGuiTableColumnFlags_WidthStretch, 0.55f);
        ImGui::TableSetupColumn("display", ImGuiTableColumnFlags_WidthStretch, 0.45f);
        ImGui::TableNextColumn();
        if (tab.active)
            drawHdrStatus(tab.status);
        else
            ImGui::TextDisabled("%s", tab.gameIsHdr ? "The game's image is not changed." : "Auto HDR is off.");
        ImGui::TableNextColumn();
        drawHdrDisplay(tab);
        ImGui::EndTable();
    }

    void ImGuiOverlay::drawHdrDisplay(const HdrTab& tab)
    {
        // Reading the EDID can take a while
        static std::shared_future<DisplayHdrCapabilities> capsFuture;
        static std::string capsMonitor;
        const auto readCaps = [&]() {
            capsMonitor = m_pSwapchain->monitorName;
            capsFuture =
                std::async(std::launch::async, [monitor = capsMonitor]() { return readEdidHdrCapabilities(monitor); });
        };
        if (!capsFuture.valid() || capsMonitor != m_pSwapchain->monitorName) readCaps();
        const bool loaded                 = capsFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        const DisplayHdrCapabilities caps = loaded ? capsFuture.get() : DisplayHdrCapabilities{};
        const bool haveCaps               = loaded && caps.source == "edid";

        char text[256];
        drawPeakBrightness(tab);

        std::snprintf(
            text, sizeof(text), "Game: %s / %s", formatName(m_pSwapchain->sourceFormat),
            colorSpaceName(m_pSwapchain->sourceColorSpace));
        oneLine(text);
        std::snprintf(
            text, sizeof(text), "Output: %s / %s", formatName(m_pSwapchain->destFormat),
            m_pSwapchain->displayEncoded ? "Encoded for display" : colorSpaceName(m_pSwapchain->destColorSpace));
        oneLine(text);
        std::snprintf(
            text, sizeof(text), "Driver: mutable formats %s, HDR metadata %s",
            m_pSwapchain->pLogicalDevice->supportsMutableFormat ? "yes" : "no",
            m_pSwapchain->pLogicalDevice->supportsHdrMetadata ? "yes" : "no");
        oneLine(text, true);

        constexpr const char* kVerify =
            "How to verify that the display uses the metadata: if it supports local dimming, watch the\n"
            "zones respond when bright highlights appear on screen. If they pulse or react to scene\n"
            "changes, the metadata is being consumed. If dimming is static regardless of content, the\n"
            "display firmware is ignoring the metadata and using its own internal scene analysis.\n"
            "The metadata test at the bottom has a pattern for this.\n\n"
            "Also sent: BT.2020 primaries, D65 white, minimum 0.0001 nits.";
        if (tab.status.measured && tab.active) {
            const float peak = tab.status.metadataPeak, average = tab.status.metadataFrameAverage;
            const float fullScreen = haveCaps ? caps.maxFrameAvgLuminance : 0.0f;
            const bool exceeded =
                peak > m_pSwapchain->hdrPeak.nits * 1.1f || (fullScreen > 0.0f && average > fullScreen * 1.1f);
            std::snprintf(
                text, sizeof(text), "Metadata: MaxCLL %.0f, MaxFALL %.0f nits%s", peak, average,
                exceeded ? " (over the display's)" : "");
            if (exceeded)
                ImGui::TextColored(kWarnColor, "%s", text);
            else
                ImGui::TextUnformatted(text);
        } else {
            ImGui::TextDisabled(
                "Metadata: %s",
                tab.active ? "fixed values, Adaptive Scene Analysis is off" : "none, HDR output is off");
        }
        tooltip(kVerify);

        if (haveCaps) {
            std::snprintf(
                text, sizeof(text), "EDID: %s (%s), HDR %s%s%s",
                caps.monitorName.empty() ? "unnamed" : caps.monitorName.c_str(), caps.connector.c_str(),
                caps.hdrSupported ? "yes" : "not reported", caps.pqSupported ? ", PQ" : "",
                caps.hlgSupported ? ", HLG" : "");
            oneLine(text);
            // 0 = the monitor doesn't tell
            const auto level = [](char (&out)[16], const char* format, float nits) {
                nits > 0.0f ? std::snprintf(out, sizeof(out), format, nits) : std::snprintf(out, sizeof(out), "?");
            };
            char highest[16], fullScreen[16], lowest[16];
            level(highest, "%.0f", caps.maxLuminance);
            level(fullScreen, "%.0f", caps.maxFrameAvgLuminance);
            level(lowest, "%.3f", caps.minLuminance);
            std::snprintf(text, sizeof(text), "  max %s, full screen %s, min %s nits", highest, fullScreen, lowest);
            oneLine(text);
            logTestText("EDID", text);
        } else {
            ImGui::TextDisabled("EDID: %s", loaded ? "not readable in /sys/class/drm" : "loading...");
            ImGui::TextUnformatted("");
        }
        if (ImGui::SmallButton("Recheck EDID")) readCaps();
    }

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
                "to try the settings and watch the graphs.\n"
                "Stays on when you close the overlay, until you turn it off here or end the game.");
        }
    }

    void ImGuiOverlay::drawHdrMetadataTest(const HdrTab& tab)
    {
        if (!tab.active) ImGui::TextColored(kWarnColor, "Needs Auto HDR or an HDR game.");
        ImGui::BeginDisabled(!tab.active);
        ImGui::TextWrapped(
            "Shows a test pattern and sends metadata of your choice, to see whether the display's own tone mapping and "
            "local dimming react to it.");
        bool debugActive = g_hdrDebugToolActive.load();
        if (ImGui::Checkbox("Show the metadata pattern", &debugActive)) {
            g_hdrDebugToolActive.store(debugActive);
            g_triggerSoftReload = true;
        }
        logTestWidget("Show the metadata pattern");
        if (debugActive) {
            ImGui::Indent(kIndentWidth);

            const char* patternNames[] = {
                "10%% APL Window (Defeats ABL)", "Flat 100%% (Max Brightness)", "Flat 5%% (Dark)"};
            int pattern = HdrDebugEffect::s_patternType.load();
            if (ImGui::BeginCombo("Pattern", patternNames[pattern])) {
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
            if (ImGui::SliderFloat("Window Area", &win, 0.01f, 1.0f, "%.2f")) HdrDebugEffect::s_windowSize.store(win);
            ImGui::PopItemWidth();

            ImGui::Spacing();
            ImGui::TextDisabled("Move the Peak Nits slider while watching the screen.");
            ImGui::TextDisabled("If the brightness/contrast of the pattern changes,");
            ImGui::TextDisabled("your display is reading and applying the metadata.");

            ImGui::Unindent(kIndentWidth);
        }
        ImGui::EndDisabled();
    }
} // namespace vkBasalt
