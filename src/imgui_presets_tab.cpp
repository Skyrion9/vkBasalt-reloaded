#include "imgui_overlay.hpp"

#include "config.hpp"
#include "effect.hpp"
#include "effect_chain.hpp"
#include "game_detect.hpp"
#include "logger.hpp"
#include "logical_swapchain.hpp"
#include "overlay_manager.hpp"
#include "share_page.hpp"
#include "test_hooks.hpp"
#include "user_presets.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace vkBasalt
{
    namespace
    {
        constexpr ImVec4 kGoodColor(0.3f, 0.9f, 0.4f, 1.0f);
        constexpr ImVec4 kBadColor(0.9f, 0.6f, 0.3f, 1.0f);
        constexpr size_t kFilterFrom = 8; // presets, fewer are found without a search field

        std::string downloadFolder()
        {
            const char* home = std::getenv("HOME");
            return std::string(home ? home : ".") + "/Downloads";
        }

        // Adds a number to the name when there is such a file already
        std::filesystem::path freePath(const std::filesystem::path& folder, const std::string& name)
        {
            std::error_code ec;
            std::filesystem::path path = folder / (name + ".conf");
            for (int i = 2; i < 100 && std::filesystem::exists(path, ec); i++)
                path = folder / (name + "_" + std::to_string(i) + ".conf");
            return path;
        }

        // Letters and digits in lower case: names of games are written with other signs in a shared preset
        std::string plainName(const std::string& text)
        {
            std::string result;
            for (const char c : text) {
                const auto byte = static_cast<unsigned char>(c);
                if (std::isalnum(byte)) result += static_cast<char>(std::tolower(byte));
            }
            return result;
        }

        float buttonWidth(const char* label)
        {
            return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        }
    } // namespace

    // The running effects with every setting written out. A saved preset only has what this game changed, and looks different
    // for somebody with another global config.
    std::string ImGuiOverlay::describeLook(std::string& problem) const
    {
        const auto chain = m_pConfig->getOption<std::vector<std::string>>("effects", {});
        if (chain.empty() || !m_pSwapchain || !g_effectsEnabled) {
            problem = "Turn on the effects you want to share first.";
            return "";
        }
        std::string names;
        std::string settings;
        for (const std::string& name : chain) {
            if (!isShareableEffect(name)) {
                problem = name + " needs a file that others don't have. Take it out of the chain to share the rest.";
                return "";
            }
            const Effect* effect = findEffect(*m_pSwapchain, name);
            if (!effect) {
                problem = name + " is not running, see the Shaders tab.";
                return "";
            }
            names += (names.empty() ? "" : ":") + name;
            for (const EffectParamDesc& p : effect->getParamDescs()) {
                if (!isShareableSetting(p.key) || p.type == ParamType::FilePath) continue;
                std::string value;
                if (p.type == ParamType::Combo) {
                    if (p.comboOptions.empty()) continue;
                    const auto last  = static_cast<double>(p.comboOptions.size() - 1);
                    const auto index = static_cast<size_t>(std::clamp(effect->getParam(p.key), 0.0, last));
                    value            = m_pConfig->getOption<std::string>(p.key, p.comboOptions[index]);
                } else {
                    value = doubleToConfigString(effect->getParam(p.key));
                    if (value.find('.') != std::string::npos) {
                        value.erase(value.find_last_not_of('0') + 1);
                        if (value.ends_with('.')) value.pop_back();
                    }
                }
                settings += p.key + "=" + value + "\n";
            }
            // Without it the effect would write the values of its own preset over these, see applyPresetBaseline
            const std::string applied = name + "PresetApplied";
            if (const auto value = m_pConfig->getOption<std::string>(applied, ""); !value.empty())
                settings += applied + "=" + value + "\n";
        }
        if (m_pConfig->getOption<bool>("fxaaWithCrystalClear", false)) settings += "fxaaWithCrystalClear=true\n";
        return "effects=" + names + "\n" + settings;
    }

    void ImGuiOverlay::showPresetMessage(const std::string& text, bool failed)
    {
        m_presetMessage = text;
        m_presetFailed  = failed;
        Logger::info("Presets: " + text);
    }

    void ImGuiOverlay::shareLook()
    {
        std::string problem;
        const std::string look = describeLook(problem);
        if (look.empty()) {
            showPresetMessage(problem, true);
            return;
        }
        const std::string inUse = m_pConfig->presetInUse();
        const std::string own   = Config::kOwnPreset;
        requestSharePage(getGameDisplayName(), look, inUse.starts_with(own) ? inUse.substr(own.size()) : "");
        m_isOpen                = false; // keeps the overlay out of the picture
        m_reopenAfterScreenshot = true;
        showPresetMessage("Taking the picture...");
    }

    void ImGuiOverlay::refreshPresets()
    {
        m_ownPresets    = m_pConfig->ownPresets();
        m_sharedPresets = userPresets();
        // Those for this game first
        const std::string game = plainName(getGameDisplayName());
        std::ranges::stable_partition(
            m_sharedPresets, [&](const UserPreset& p) { return !p.game.empty() && plainName(p.game) == game; });
        m_presetToDelete.clear();
        m_presetBrowser.refresh();
    }

    void ImGuiOverlay::savePresetAs(const std::string& name)
    {
        // The settings of the effect that is open in the Shaders tab
        if (m_pSwapchain && m_selectedEffectIndex < m_cachedAllEffects.size())
            storeParamsInConfig(findEffect(*m_pSwapchain, m_cachedAllEffects[m_selectedEffectIndex]));
        if (!m_pConfig->savePreset(name)) {
            showPresetMessage("Could not save " + name + ". A name can't contain /", true);
            return;
        }
        if (!m_hasUnsavedChanges) m_pConfig->savePerGame(); // remembers which preset is in use
        showPresetMessage("Saved " + name);
        refreshPresets();
    }

    void ImGuiOverlay::importPreset(const std::string& path)
    {
        namespace fs = std::filesystem;
        const fs::path source(path);
        m_presetImportFolder = source.parent_path().string();
        std::error_code ec;
        fs::create_directories(Config::presetDir(), ec);
        const fs::path target = freePath(Config::presetDir(), source.stem().string());
        fs::copy_file(source, target, ec);
        if (ec)
            showPresetMessage("Import failed: " + ec.message(), true);
        else
            showPresetMessage("Imported " + target.stem().string());
        refreshPresets();
    }

    void ImGuiOverlay::exportPreset(const std::string& name)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(downloadFolder(), ec);
        const fs::path target = freePath(downloadFolder(), name);
        fs::copy_file(Config::presetDir() + "/" + name + ".conf", target, ec);
        if (ec)
            showPresetMessage("Export failed: " + ec.message(), true);
        else
            showPresetMessage("Exported to " + target.string());
        m_presetBrowser.refresh();
    }

    void ImGuiOverlay::applyPreset(bool loaded)
    {
        if (!loaded) {
            showPresetMessage("That did not work, nothing was changed. Is the disk full, or a file gone?", true);
            return;
        }
        m_pConfig->savePerGame();
        m_uiParamCache.clear();
        m_presetMessage.clear();
        m_hasUnsavedChanges = false;
        m_previewDirty      = false;
        m_chainCacheDirty   = true;
        g_triggerSoftReload = true;
    }

    void ImGuiOverlay::drawPresetToolbar()
    {
        static char name[256] = {};
        const bool taken      = std::ranges::any_of(m_ownPresets, [&](const UserPreset& p) { return p.name == name; });
        const char* save      = taken ? "Replace" : "Save";
        const float spacing   = ImGui::GetStyle().ItemSpacing.x;
        const float buttons   = buttonWidth("Replace") + buttonWidth("Close Browser") + buttonWidth("Share My Look");
        ImGui::SetNextItemWidth(std::max(150.0f, ImGui::GetContentRegionAvail().x - buttons - spacing * 3.0f));
        bool wantsSave = ImGui::InputTextWithHint(
            "##preset_name", "Name your current look (optional)", name, sizeof(name),
            ImGuiInputTextFlags_EnterReturnsTrue);
        logTestWidget("Preset name");
        ImGui::SameLine();
        wantsSave |= ImGui::Button(save, ImVec2(buttonWidth("Replace"), 0.0f));
        logTestWidget("Save preset");
        if (taken) ImGui::SetItemTooltip("You have a preset with this name. It gets the current look.");
        if (wantsSave) {
            // Without a keyboard, or where the game keeps the letters to itself, the preset still gets a name
            savePresetAs(name[0] != '\0' ? name : freePath(Config::presetDir(), "My look").stem().string());
            if (!m_presetFailed) name[0] = '\0';
        }

        ImGui::SameLine();
        m_presetBrowser.drawButton(m_presetImportFolder.empty() ? downloadFolder() : m_presetImportFolder, "Import...");
        ImGui::SetItemTooltip("Adds a preset from a .conf file.");
        ImGui::SameLine();
        if (ImGui::Button("Share My Look")) shareLook();
        logTestWidget("Share My Look");
        ImGui::SetItemTooltip(
            "Takes a picture and writes a page with it and your settings to your Downloads folder.\nOpen it in a "
            "browser to send your look to other players. Nothing is sent from here.");
        if (const auto picked = m_presetBrowser.draw(kFileBrowserHeight)) importPreset(*picked);
    }

    // One line that is always there, so that the list below doesn't move
    void ImGuiOverlay::drawPresetInUse()
    {
        const std::string inUse  = m_pConfig->presetInUse();
        const UserPreset* preset = nullptr;
        for (const UserPreset& p : m_ownPresets)
            if (inUse == Config::kOwnPreset + p.id) preset = &p;
        for (const UserPreset& p : m_sharedPresets)
            if (inUse == Config::kSharedPreset + p.id) preset = &p;

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("In use:");
        ImGui::SameLine();
        if (preset) {
            const bool changed = m_pConfig->differsFromPreset(*preset);
            logTestText("Preset in use", changed ? "changed" : "unchanged");
            ImGui::TextColored(kGoodColor, "%s%s", preset->name.c_str(), changed ? ", changed by you" : "");
            if (changed) ImGui::SetItemTooltip("Give it a name above to keep your changes as a preset.");
        } else {
            ImGui::TextUnformatted("your own settings");
        }
        if (m_pConfig->canRestoreOwnSettings()) {
            ImGui::SameLine();
            if (ImGui::Button("Back to My Settings")) applyPreset(m_pConfig->restoreOwnSettings());
            logTestWidget("Back to My Settings");
            ImGui::SetItemTooltip("Brings back what this game had before you tried presets.");
        }
        if (!m_presetMessage.empty()) {
            ImGui::PushTextWrapPos();
            ImGui::TextColored(m_presetFailed ? kBadColor : kGoodColor, "%s", m_presetMessage.c_str());
            ImGui::PopTextWrapPos();
        }
    }

    void ImGuiOverlay::drawPresetRow(const UserPreset& preset, bool own)
    {
        const bool inUse = m_pConfig->presetInUse() == (own ? Config::kOwnPreset : Config::kSharedPreset) + preset.id;
        const std::string mark = own ? "own " : "";
        ImGui::PushID(preset.id.c_str());
        ImGui::TableNextRow();

        ImGui::TableNextColumn();
        if (ImGui::Button(inUse ? "Reset" : "Use", ImVec2(buttonWidth("Reset"), 0.0f)))
            applyPreset(own ? m_pConfig->loadPreset(preset.id) : m_pConfig->useUserPreset(preset));
        logTestWidget(("Use " + mark + preset.id).c_str());
        ImGui::SetItemTooltip(
            own ? "Everything you saved in it, also hotkeys and HDR if this game had its own."
                : "Changes the effects only. Hotkeys, HDR and other settings stay.");

        ImGui::TableNextColumn();
        ImGui::PushTextWrapPos();
        ImGui::AlignTextToFramePadding();
        if (inUse)
            ImGui::TextColored(kGoodColor, "%s", preset.name.c_str());
        else
            ImGui::TextUnformatted(preset.name.c_str());
        if (!preset.author.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("by %s", preset.author.c_str());
        }
        if (!preset.about.empty()) ImGui::TextUnformatted(preset.about.c_str());
        ImGui::TextDisabled(
            "%s%s%s", preset.game.c_str(), preset.game.empty() ? "" : "  |  ",
            preset.effects.empty() ? "no effects" : preset.effects.c_str());
        ImGui::PopTextWrapPos();

        ImGui::TableNextColumn();
        if (own) {
            if (ImGui::Button("Export")) exportPreset(preset.id);
            logTestWidget(("Export " + preset.id).c_str());
            ImGui::SetItemTooltip("Copies the file to your Downloads folder.");
            ImGui::SameLine();
            const bool asked = m_presetToDelete == preset.id;
            if (ImGui::Button(asked ? "Sure?###delete" : "Delete###delete", ImVec2(buttonWidth("Delete"), 0.0f))) {
                if (asked) {
                    if (m_pConfig->deletePreset(preset.id))
                        showPresetMessage("Deleted " + preset.name);
                    else
                        showPresetMessage("Could not delete " + preset.name, true);
                    m_presetsFrame = -2; // reads the list again in the next frame, this one still draws it
                } else {
                    m_presetToDelete = preset.id;
                }
            } else if (asked && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsItemHovered()) {
                m_presetToDelete.clear();
            }
            logTestWidget(("Delete " + preset.id).c_str());
        }
        ImGui::PopID();
    }

    void ImGuiOverlay::drawPresetsTab()
    {
        const int frame = ImGui::GetFrameCount();
        if (frame > m_presetsFrame + 1) refreshPresets();
        m_presetsFrame = frame;
        if (const auto result = takeShareResult()) showPresetMessage(result->text, result->failed);

        drawPresetToolbar();
        drawPresetInUse();
        ImGui::Separator();

        const bool hasFilter = m_ownPresets.size() + m_sharedPresets.size() >= kFilterFrom;
        if (hasFilter) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint(
                "##preset_filter", "Search by name, game, player or effect", m_presetFilter, sizeof(m_presetFilter));
        }
        const std::string filter = hasFilter ? plainName(m_presetFilter) : "";

        ImGui::BeginChild("##presets");
        const auto section = [&](const char* label, const char* id, const char* hint,
                                 const std::vector<UserPreset>& presets, bool own) {
            const std::string header = std::string(label) + " (" + std::to_string(presets.size()) + ")###" + id;
            if (!ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) return;
            if (presets.empty()) {
                ImGui::PushTextWrapPos();
                ImGui::TextDisabled("%s", hint);
                ImGui::PopTextWrapPos();
                return;
            }
            bool any = false;
            if (ImGui::BeginTable(id, 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn("use");
                ImGui::TableSetupColumn("preset", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("file");
                for (const UserPreset& preset : presets) {
                    // Apart from each other, so that a word doesn't match across two of them
                    const std::string text = plainName(preset.name) + " " + plainName(preset.author) + " "
                                             + plainName(preset.game) + " " + plainName(preset.effects);
                    if (text.find(filter) == std::string::npos) continue;
                    drawPresetRow(preset, own);
                    any = true;
                }
                ImGui::EndTable();
            }
            if (!any) ImGui::TextDisabled("Nothing matches the search");
        };
        section("My Presets", "own_presets", "None yet. Name your current look above to keep it.", m_ownPresets, true);
        section(
            "From Other Players", "shared_presets",
            "This version has none yet. Share My Look sends yours in, it could be the first.", m_sharedPresets, false);
        ImGui::EndChild();
    }
} // namespace vkBasalt
