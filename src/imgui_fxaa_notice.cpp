#include "imgui_overlay.hpp"

#include <chrono>
#include <optional>
#include <string>

#include "config.hpp"
#include "layer_globals.hpp"
#include "test_hooks.hpp"

namespace vkBasalt
{
    namespace
    {
        constexpr const char* kPopup          = "FXAA and CrystalClear";
        constexpr std::chrono::seconds kShown = std::chrono::seconds(15);
        std::optional<std::chrono::steady_clock::time_point> s_shownSince;
    } // namespace

    bool ImGuiOverlay::showsMessage() const
    {
        const Config::FxaaReplacement& replaced = Config::s_fxaaReplacement;
        // A screenshot waits for a frame without it
        return replaced.pending && !replaced.announced && g_effectsEnabled.load() && !g_triggerScreenshot.load();
    }

    void ImGuiOverlay::drawFxaaMessage()
    {
        const auto now = std::chrono::steady_clock::now();
        if (!s_shownSince) s_shownSince = now;
        if (now - *s_shownSince > kShown) Config::s_fxaaReplacement.announced = true;

        const float margin = ImGui::GetFontSize() * 2.0f;
        ImGui::SetNextWindowPos(
            ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, margin), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::Begin(
            "##fxaa_message", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize
                | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
        ImGui::TextUnformatted("vkBasalt: FXAA next to CrystalClear was replaced by CrystalClear's built in FXAA.");
        ImGui::Text(
            "Press %s to keep it that way or to use both.",
            m_pConfig->getOption<std::string>("overlayToggleKey", "Home").c_str());
        ImGui::End();
        logTestText("FXAA message", "shown");
    }

    void ImGuiOverlay::drawFxaaQuestion()
    {
        if (!Config::s_fxaaReplacement.pending) return;
        Config::s_fxaaReplacement.announced = true; // it is on screen here
        if (!ImGui::IsPopupOpen(kPopup)) ImGui::OpenPopup(kPopup);

        const ImVec2 middle(ImGui::GetIO().DisplaySize.x * 0.5f, ImGui::GetIO().DisplaySize.y * 0.4f);
        ImGui::SetNextWindowPos(middle, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        if (!ImGui::BeginPopupModal(
                kPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
            return;
        ImGui::TextUnformatted(
            "FXAA ran back to back with CrystalClear, which has FXAA built in.\n"
            "FXAA was removed from the chain and \"Enable AA\" of CrystalClear turned on.\n\n"
            "The two don't look exactly the same: the built in one smooths strong edges more,\n"
            "two separate shaders smooth faint edges more.");
        ImGui::Spacing();

        const auto finish = [&]() {
            m_pConfig->savePerGame();
            m_uiParamCache.clear();
            m_chainCacheDirty = true;
            ImGui::CloseCurrentPopup();
        };
        if (ImGui::Button("Use the built in FXAA")) {
            m_pConfig->acceptFxaaReplacement();
            finish();
        }
        logTestWidget("Use the built in FXAA");
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Use both anyway")) {
            m_pConfig->keepFxaaNextToCrystalClear();
            finish();
            g_triggerPreviewReload = true;
        }
        logTestWidget("Use both anyway");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Remembered for this game. Settings tab, Pass merging, changes it again.");
        ImGui::EndPopup();
    }
} // namespace vkBasalt
