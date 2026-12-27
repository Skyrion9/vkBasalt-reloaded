#include "imgui_overlay.hpp"
#include "effect_chain.hpp"
#include "overlay_manager.hpp"
#include "logical_swapchain.hpp"
#include "config.hpp"
#include "effect.hpp"
#include "imgui.h"
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace vkBasalt
{

    void ImGuiOverlay::drawPresetsTab()
    {
        ImGui::Text("Preset Management");
        ImGui::Separator();
        ImGui::Spacing();

        // Save New Preset
        static char presetName[256] = {};

        ImGui::PushItemWidth(300);
        ImGui::InputTextWithHint("##preset_name", "New preset name", presetName, sizeof(presetName));
        ImGui::PopItemWidth();
        ImGui::SameLine();

        if (ImGui::Button("Save Current as Preset")) {
            if (presetName[0] != '\0') {
                // Resolve selected effect by name from the unified allEffects list
                if (m_pSwapchain && m_selectedEffectIndex < m_cachedAllEffects.size()) {
                    std::string selectedName = m_cachedAllEffects[m_selectedEffectIndex];
                    storeParamsInConfig(findEffect(*m_pSwapchain, selectedName));
                }
                std::string nameStr = presetName;
                if (m_pConfig->savePreset(nameStr)) {
                    presetName[0]     = '\0';
                    m_presetStatusMsg = "Saved preset: " + nameStr;
                } else {
                    m_presetStatusMsg = "Failed to save: " + nameStr + ". A name can't contain /";
                }
                m_presetStatusTime = ImGui::GetTime();
                m_presetBrowser.refresh();
            }
        }

        ImGui::Spacing();

        // Import from File
        const char* homeVariable    = std::getenv("HOME");
        const std::string downloads = std::string(homeVariable ? homeVariable : ".") + "/Downloads";
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Import a preset (.conf):");
        ImGui::SameLine();
        m_presetBrowser.drawButton(m_presetImportFolder.empty() ? downloads : m_presetImportFolder);
        if (const auto picked = m_presetBrowser.draw(kFileBrowserHeight)) {
            const std::filesystem::path source(*picked);
            m_presetImportFolder   = source.parent_path().string();
            const std::string stem = source.stem().string();
            std::error_code ec;
            std::filesystem::create_directories(Config::presetDir(), ec);
            // If a preset with this name already exists, append a number
            std::string name = stem;
            for (int i = 2; i < 100 && std::filesystem::exists(Config::presetDir() + "/" + name + ".conf", ec); i++)
                name = stem + "_" + std::to_string(i);
            std::filesystem::copy_file(
                source, Config::presetDir() + "/" + name + ".conf", std::filesystem::copy_options::overwrite_existing,
                ec);
            m_presetStatusMsg  = ec ? "Import failed: " + ec.message() : "Imported: " + name;
            m_presetStatusTime = ImGui::GetTime();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Status message (auto-dismiss after 5 seconds)
        if (!m_presetStatusMsg.empty()) {
            float elapsed = ImGui::GetTime() - m_presetStatusTime;
            if (elapsed < 5.0f) {
                bool isError = m_presetStatusMsg.find("failed") != std::string::npos
                               || m_presetStatusMsg.find("Failed") != std::string::npos;
                if (isError) {
                    ImGui::TextColored(ImVec4(0.9f, 0.3f, 0.3f, 1.0f), "%s", m_presetStatusMsg.c_str());
                } else {
                    ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "%s", m_presetStatusMsg.c_str());
                }
            } else {
                m_presetStatusMsg.clear();
            }
        }

        // Saved Presets List
        auto presets = m_pConfig->listPresets();
        if (presets.empty()) {
            ImGui::TextDisabled("No presets saved yet. Save one above or import a .conf file.");
            return;
        }

        ImGui::Text("Saved Presets (%d):", static_cast<int>(presets.size()));
        ImGui::Spacing();

        for (size_t i = 0; i < presets.size(); i++) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::Text("%s", presets[i].c_str());
            ImGui::SameLine(300);

            if (ImGui::Button("Load")) {
                m_pConfig->loadPreset(presets[i]);
                m_pConfig->savePerGame();
                g_triggerSoftReload = true;
            }

            ImGui::SameLine();
            if (ImGui::Button("Export")) {
                const char* home         = std::getenv("HOME");
                std::string downloadsDir = std::string(home ? home : ".") + "/Downloads";
                std::error_code ec;
                std::filesystem::create_directories(downloadsDir, ec);

                std::string srcPath  = Config::presetDir() + "/" + presets[i] + ".conf";
                std::string destPath = downloadsDir + "/" + presets[i] + ".conf";

                // Avoid overwriting existing files in Downloads
                if (std::filesystem::exists(destPath, ec)) {
                    for (int j = 2; j < 100; j++) {
                        destPath = downloadsDir + "/" + presets[i] + "_" + std::to_string(j) + ".conf";
                        if (!std::filesystem::exists(destPath, ec)) break;
                    }
                }

                std::filesystem::copy_file(srcPath, destPath, std::filesystem::copy_options::overwrite_existing, ec);
                if (!ec) {
                    m_presetStatusMsg = "Exported to: " + destPath;
                    m_presetBrowser.refresh();
                } else {
                    m_presetStatusMsg = "Export failed: " + ec.message();
                }
                m_presetStatusTime = ImGui::GetTime();
            }

            ImGui::SameLine();
            if (ImGui::Button("Delete")) {
                m_pConfig->deletePreset(presets[i]);
                m_presetBrowser.refresh();
            }
            ImGui::PopID();
        }
    }
} // namespace vkBasalt
