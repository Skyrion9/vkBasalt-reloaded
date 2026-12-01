#include "imgui_overlay.hpp"
#include "overlay_manager.hpp"
#include "logical_swapchain.hpp"
#include "config.hpp"
#include "effect.hpp"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace vkBasalt
{

    static std::string serializeChain(const std::vector<std::string>& chain)
    {
        std::string result;
        for (size_t j = 0; j < chain.size(); j++) {
            if (j) result += ":";
            result += chain[j];
        }
        return result;
    }

    static constexpr auto kBuiltInEffects = std::to_array<const char*>(
        {"fxaa", "cas", "deband", "smaa", "cmaa2", "lut", "dls", "clarity", "clarityrcas", "crystalclear"});

    // Effect category priority for auto sort
    static int getEffectSortPriority(const std::string& name)
    {
        // 0. Conservative AA (safe to combine with SMAA or FXAA e.g. SMAA tuned for diagonals only)
        if (name == "cmaa2") return 0;
        // 1. Semi-conservative AA
        if (name == "smaa") return 1;
        // 2. Non-conservative AA
        if (name == "fxaa") return 2;
        // 3. Debanding
        if (name == "deband") return 3;
        // 4. Color grading / LUT
        if (name == "lut") return 4;
        // 5. Standalone sharpening (contrast aware)
        if (name == "cas") return 5;
        // 5. Standalone sharpening (contrast aware, more heuristics)
        if (name == "clarity" || name == "clarityrcas") return 6;
        // 6. CrystalClear (well gated sharp., colorgraded, avoid use with other sharp.)
        if (name == "crystalclear") return 7;
        // 7. Aggressive sharpening (Limited only by noise)
        if (name == "dls") return 8;
        // 8. Unknown / ReShade effects
        return 9;
    }

    void ImGuiOverlay::drawParamWidget(const EffectParamDesc* p, Effect* selectedEffect)
    {
        auto paramContextMenu = [&]() {
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Reset to Default")) {
                    resetParamToConfig(*p, true, selectedEffect);
                    g_triggerPreviewReload = true;
                }
                ImGui::EndPopup();
            }
        };

        switch (p->type) {
            case ParamType::Float: {
                auto val        = static_cast<float>(getUIParam(p->key, selectedEffect));
                float step      = (p->step > 0) ? static_cast<float>(p->step) : 0.01f;
                auto range      = static_cast<float>(p->maxVal - p->minVal);
                float dragSpeed = range / kDragSpeedDivisor;
                bool changed    = false;
                ImGui::PushItemWidth(ImGui::CalcItemWidth());
                if (ImGui::DragFloat(
                        p->label.c_str(), &val, dragSpeed, static_cast<float>(p->minVal), static_cast<float>(p->maxVal),
                        "%.3f"))
                    changed = true;
                if (ImGui::IsItemFocused() && !ImGui::IsItemActive()) {
                    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                        val -= step;
                        changed = true;
                    }
                    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                        val += step;
                        changed = true;
                    }
                }
                ImGui::PopItemWidth();
                if (changed) {
                    val = std::clamp(val, static_cast<float>(p->minVal), static_cast<float>(p->maxVal));
                    setUIParam(p->key, static_cast<double>(val));
                    selectedEffect->setParam(p->key, static_cast<double>(val));
                    setConfigDebounced(p->key, doubleToConfigString(val), true);
                }
                paramContextMenu();
                break;
            }
            case ParamType::Int: {
                int val         = static_cast<int>(getUIParam(p->key, selectedEffect));
                int step        = (p->step > 0) ? static_cast<int>(p->step) : 1;
                auto range      = static_cast<float>(p->maxVal - p->minVal);
                float dragSpeed = std::max(0.05f, range / kDragSpeedDivisor);
                bool changed    = false;
                ImGui::PushItemWidth(ImGui::CalcItemWidth());
                if (ImGui::DragInt(
                        p->label.c_str(), &val, dragSpeed, static_cast<int>(p->minVal), static_cast<int>(p->maxVal)))
                    changed = true;
                if (ImGui::IsItemFocused() && !ImGui::IsItemActive()) {
                    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                        val -= step;
                        changed = true;
                    }
                    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                        val += step;
                        changed = true;
                    }
                }
                ImGui::PopItemWidth();
                if (changed) {
                    val = std::clamp(val, static_cast<int>(p->minVal), static_cast<int>(p->maxVal));
                    setUIParam(p->key, static_cast<double>(val));
                    selectedEffect->setParam(p->key, static_cast<double>(val));
                    setConfigDebounced(p->key, std::to_string(val), true);
                }
                paramContextMenu();
                break;
            }
            case ParamType::Bool: {
                bool val = getUIParam(p->key, selectedEffect) > 0.5;
                if (ImGui::Checkbox(p->label.c_str(), &val)) {
                    setUIParam(p->key, val ? 1.0 : 0.0);
                    selectedEffect->setParam(p->key, val ? 1.0 : 0.0);
                    setConfigImmediate(p->key, val ? "1" : "0", true);
                    g_triggerPreviewReload = true;
                }
                paramContextMenu();
                break;
            }
            case ParamType::Combo: {
                int currentIdx      = static_cast<int>(getUIParam(p->key, selectedEffect));
                currentIdx          = std::clamp(currentIdx, 0, static_cast<int>(p->comboOptions.size()) - 1);
                const char* preview = p->comboOptions.empty() ? "" : p->comboOptions[currentIdx].c_str();
                if (ImGui::BeginCombo(p->label.c_str(), preview)) {
                    bool justOpened = ImGui::IsWindowAppearing();
                    for (size_t ci = 0; ci < p->comboOptions.size(); ci++) {
                        bool is_sel = (std::cmp_equal(currentIdx, ci));
                        if (ImGui::Selectable(p->comboOptions[ci].c_str(), is_sel)) {
                            setUIParam(p->key, static_cast<double>(ci));
                            selectedEffect->setParam(p->key, static_cast<double>(ci));
                            if (p->key == "crystalclearPreset") {
                                m_pConfig->setOption("crystalclearPresetApplied", "");
                                m_pendingCacheClear = true;
                            }
                            if (p->key == "smaaPreset") {
                                m_pConfig->setOption("smaaPresetApplied", "");
                                m_pendingCacheClear = true;
                            }
                            if (p->key == "cmaa2QualityPreset") {
                                m_pConfig->setOption("cmaa2PresetApplied", "");
                                m_pendingCacheClear = true;
                            }
                            setConfigImmediate(p->key, p->comboOptions[ci], true);
                            g_triggerPreviewReload = true;
                        }
                        if (is_sel && justOpened) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                paramContextMenu();
                break;
            }
            case ParamType::FilePath: {
                auto currentPath   = m_pConfig->getOption<std::string>(p->key, "");
                char pathBuf[1024] = {};
                strncpy(pathBuf, currentPath.c_str(), sizeof(pathBuf) - 1);
                ImGui::Text("%s", p->label.c_str());
                ImGui::PushItemWidth(-1.0f);
                if (ImGui::InputText("##filepath", pathBuf, sizeof(pathBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    setConfigDebounced(p->key, std::string(pathBuf), true);
                }
                ImGui::PopItemWidth();

                if (m_browserDir.empty()) {
                    const char* home = getenv("HOME");
                    m_browserDir     = home ? std::string(home) : ".";
                }
                if (ImGui::Button("Browse...")) {
                    m_showBrowser = !m_showBrowser;
                }
                if (m_showBrowser) {
                    if (m_browserDir != m_browserCachedDir) {
                        m_browserEntries.clear();
                        std::error_code ec;
                        if (std::filesystem::exists(m_browserDir, ec)) {
                            for (auto& entry : std::filesystem::directory_iterator(m_browserDir, ec)) {
                                BrowserEntry be;
                                be.path  = entry.path().string();
                                be.name  = entry.path().filename().string();
                                be.isDir = entry.is_directory();
                                m_browserEntries.push_back(std::move(be));
                            }
                        }
                        m_browserCachedDir = m_browserDir;
                    }

                    ImGui::BeginChild("##file_browser", ImVec2(0, kFileBrowserHeight), true);
                    ImGui::Text("Directory: %s", m_browserDir.c_str());

                    for (const auto& entry : m_browserEntries) {
                        if (entry.isDir) {
                            if (ImGui::Selectable(("[DIR] " + entry.name).c_str())) {
                                m_browserDir = entry.path;
                            }
                        } else if (entry.name.size() > 5 && entry.name.substr(entry.name.size() - 5) == ".cube") {
                            if (ImGui::Selectable(entry.name.c_str())) {
                                setConfigImmediate(p->key, entry.path, true);
                                g_triggerPreviewReload = true;
                                m_showBrowser          = false;
                            }
                        }
                    }
                    if (ImGui::Button(".. (parent)")) {
                        std::filesystem::path parent = std::filesystem::path(m_browserDir).parent_path();
                        if (!parent.empty()) m_browserDir = parent.string();
                    }
                    ImGui::EndChild();
                }
                break;
            }
        }
    }

    void ImGuiOverlay::drawShadersTab()
    {
        if (!m_pSwapchain) {
            ImGui::Text("No swapchain.");
            return;
        }
        drawChainPanel();
        ImGui::SameLine();
        drawEffectParamsPanel();

        // Single apply point. Mutating the chain changed widget IDs under the nav cursor and let Enter immediately undo the edit.
        if (m_hasPendingChainEdit) {
            m_hasPendingChainEdit    = false;
            m_chainEditKeyLatch      = true;
            m_chainEditCooldownUntil = static_cast<float>(ImGui::GetTime()) + 0.20f;
            setConfigImmediate("effects", serializeChain(m_pendingChainList), true);
            g_triggerPreviewReload = true;
            m_chainCacheDirty      = true;
        }
    }

    void ImGuiOverlay::drawChainPanel()
    {
        ImGui::BeginChild("##shader_list", ImVec2(kChainPanelWidth, 0), true);

        // Rebuild cache only when a reload trigger fired
        if (m_chainCacheDirty || g_triggerPreviewReload || g_triggerSoftReload || g_triggerRevertReload) {
            m_cachedChainList = m_pConfig->getOption<std::vector<std::string>>("effects", {});
            // Filter out empty strings that might result from parsing an empty "effects=" key
            std::erase_if(m_cachedChainList, [](const std::string& s) { return s.empty(); });
            // Keep previously listed non-builtin names so removing a ReShade effect from the chain
            // doesn't drop it from the picker and shift every index after it.
            auto previousAll = m_cachedAllEffects;
            m_cachedAllEffects.clear();
            for (const char* b : kBuiltInEffects)
                m_cachedAllEffects.emplace_back(b);
            auto appendIfNew = [&](const std::string& name) {
                for (const char* b : kBuiltInEffects)
                    if (name == b) return;
                if (std::ranges::find(m_cachedAllEffects, name) == m_cachedAllEffects.end())
                    m_cachedAllEffects.push_back(name);
            };
            for (auto& name : m_cachedChainList)
                appendIfNew(name);
            for (auto& name : previousAll)
                appendIfNew(name);
            m_chainCacheDirty = false;
        }

        std::vector<std::string> chainList   = m_cachedChainList;
        std::vector<std::string>& allEffects = m_cachedAllEffects;

        auto isInChain = [&](const std::string& name) { return std::ranges::find(chainList, name) != chainList.end(); };

        // Ignore chain activations until Enter/Space are released, plus a short cooldown.
        // Without this, pressing Enter reactivates whichever row moved under the nav cursor and undoes the edit.
        bool activationDown = ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter)
                              || ImGui::IsKeyDown(ImGuiKey_Space);
        if (!activationDown) m_chainEditKeyLatch = false;
        bool allowChainEdit = !m_chainEditKeyLatch && (ImGui::GetTime() >= m_chainEditCooldownUntil);

        if (m_selectedEffectIndex >= allEffects.size()) m_selectedEffectIndex = 0;

        // Resolve selection by name. Index based selection drifts when a chain edit rebuilds the picker,
        // and the old default block force jumped to chainList[0] whenever the selection left the chain.
        if (!m_selectedEffectName.empty()) {
            for (size_t i = 0; i < allEffects.size(); i++) {
                if (allEffects[i] == m_selectedEffectName) {
                    m_selectedEffectIndex = i;
                    break;
                }
            }
        } else if (!chainList.empty()) {
            for (size_t i = 0; i < allEffects.size(); i++) {
                if (allEffects[i] == chainList[0]) {
                    m_selectedEffectIndex = i;
                    break;
                }
            }
        }
        if (!allEffects.empty()) m_selectedEffectName = allEffects[m_selectedEffectIndex];

        auto queueChainEdit = [&](std::vector<std::string> next) {
            m_pendingChainList    = std::move(next);
            m_hasPendingChainEdit = true;
        };

        // Master effects toggle indicator/button
        bool effectsEnabled = g_effectsEnabled.load();
        if (effectsEnabled) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.50f, 0.15f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.60f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.10f, 0.40f, 0.10f, 1.0f));
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.50f, 0.15f, 0.15f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.60f, 0.20f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.40f, 0.10f, 0.10f, 1.0f));
        }
        if (ImGui::Button(effectsEnabled ? "[ON] vkBasalt Effects" : "[OFF] vkBasalt Effects")) {
            g_effectsEnabled = !effectsEnabled;
        }
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Click to toggle all effects on/off (or press the toggle keybind)");
        }

        ImGui::Separator();
        ImGui::Text("Effect Chain");
        ImGui::TextDisabled("Checked = active, order top to bottom");
        ImGui::Separator();

        // Active effects iterate chainList directly so visual order = execution order
        for (size_t ci = 0; ci < chainList.size(); ci++) {
            // Map back to allEffects index for selection tracking
            size_t allIdx = 0;
            for (size_t i = 0; i < allEffects.size(); i++) {
                if (allEffects[i] == chainList[ci]) {
                    allIdx = i;
                    break;
                }
            }
            ImGui::PushID(chainList[ci].c_str());

            bool checked = true;
            if (ImGui::Checkbox("##en", &checked) && allowChainEdit) {
                auto next = chainList;
                next.erase(next.begin() + ci);
                queueChainEdit(std::move(next));
            }
            ImGui::SameLine();

            float arrowBtnSize     = ImGui::GetFrameHeight();
            float spacing          = ImGui::GetStyle().ItemSpacing.x;
            float arrowsTotalWidth = arrowBtnSize * 2 + spacing * 3;
            float selectableWidth  = ImGui::GetContentRegionAvail().x - arrowsTotalWidth;

            bool is_selected = (m_selectedEffectIndex == allIdx);
            if (ImGui::Selectable(
                    chainList[ci].c_str(), is_selected, 0, ImVec2(selectableWidth, ImGui::GetFrameHeight()))) {
                m_selectedEffectIndex = allIdx;
                m_selectedEffectName  = chainList[ci];
            }

            // Up arrow
            ImGui::SameLine(0, spacing);
            ImGui::BeginDisabled(ci == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up) && allowChainEdit) {
                auto next = chainList;
                std::iter_swap(next.begin() + ci, next.begin() + ci - 1);
                queueChainEdit(std::move(next));
            }
            ImGui::EndDisabled();

            // Down arrow
            ImGui::SameLine();
            ImGui::BeginDisabled(ci == chainList.size() - 1);
            if (ImGui::ArrowButton("##down", ImGuiDir_Down) && allowChainEdit) {
                auto next = chainList;
                std::iter_swap(next.begin() + ci, next.begin() + ci + 1);
                queueChainEdit(std::move(next));
            }
            ImGui::EndDisabled();

            ImGui::PopID();
        }

        ImGui::Separator();
        ImGui::TextDisabled("Inactive:");

        // Inactive effects (not in chain)
        for (size_t i = 0; i < allEffects.size(); i++) {
            if (isInChain(allEffects[i])) continue;
            ImGui::PushID(allEffects[i].c_str());

            bool checked = false;
            if (ImGui::Checkbox("##en", &checked) && allowChainEdit) {
                auto next = chainList;
                next.push_back(allEffects[i]);
                queueChainEdit(std::move(next));
            }
            ImGui::SameLine();

            bool is_selected = (m_selectedEffectIndex == i);
            ImVec4 col(0.5f, 0.5f, 0.5f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            float selWidth = ImGui::GetContentRegionAvail().x;
            if (ImGui::Selectable(allEffects[i].c_str(), is_selected, 0, ImVec2(selWidth, ImGui::GetFrameHeight()))) {
                m_selectedEffectIndex = i;
                m_selectedEffectName  = allEffects[i];
            }
            ImGui::PopStyleColor();

            ImGui::PopID();
        }

        ImGui::Separator();

        if (ImGui::Button("Auto-Sort (AA > Deband > Color > Contrast > Sharpen)") && allowChainEdit) {
            auto next = chainList;
            std::ranges::stable_sort(next, [](const std::string& a, const std::string& b) {
                return getEffectSortPriority(a) < getEffectSortPriority(b);
            });
            queueChainEdit(std::move(next));
        }

        ImGui::EndChild();
    }

    void ImGuiOverlay::drawEffectParamsPanel()
    {
        ImGui::BeginChild("##effect_params", ImVec2(0, 0), true);
        if (m_cachedAllEffects.empty()) {
            ImGui::TextWrapped("No effects available.");
            ImGui::EndChild();
            return;
        }
        std::string selectedName = m_cachedAllEffects[m_selectedEffectIndex];
        bool inChain             = std::ranges::find(m_cachedChainList, selectedName) != m_cachedChainList.end();

        ImGui::Text("Effect: %s", selectedName.c_str());
        if (!g_effectsEnabled) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.9f, 0.3f, 0.3f, 1.0f), "[BYPASSED]");
        } else if (inChain) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "[ACTIVE]");
        } else {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1.0f), "[INACTIVE]");
        }

        // Find the live effect object
        Effect* selectedEffect = nullptr;
        for (auto& eff : m_pSwapchain->effects)
            if (eff->getName() == selectedName) {
                selectedEffect = eff.get();
                break;
            }

        // Clear stale UI cache after a preset-triggered reload has recreated the effect, put here as reload happens between frames.
        if (m_pendingCacheClear) {
            m_uiParamCache.clear();
            m_pendingCacheClear = false;
        }

        // Reset button right aligned in the row
        if (selectedEffect) {
            float resetWidth = ImGui::CalcTextSize("Reset to Default").x + ImGui::GetStyle().FramePadding.x * 2.0f;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - resetWidth);
            if (ImGui::Button("Reset to Default")) {
                const auto& resetParams = selectedEffect->getParamDescs();
                for (const auto& p : resetParams)
                    resetParamToConfig(p, true, selectedEffect);
                g_triggerPreviewReload = true;
            }
        }

        ImGui::Separator();

        if (!selectedEffect) {
            ImGui::TextWrapped("Tick the checkbox to add this effect to the chain and edit its parameters.");
            ImGui::EndChild();
            return;
        }

        drawFp16EffectControl(selectedEffect);

        const auto& params = selectedEffect->getParamDescs();

        // Quality level gating (CrystalClear and future effects with quality tiers)
        int currentQuality    = 4;
        bool hasQualityGating = false;
        for (const auto& p : params) {
            if (p.key.find("QualityLevel") != std::string::npos || p.key.find("qualityLevel") != std::string::npos) {
                hasQualityGating = true;
                currentQuality   = static_cast<int>(selectedEffect->getParam(p.key));
                break;
            }
        }

        // Search filter
        if (m_focusSearch) {
            ImGui::SetKeyboardFocusHere();
            m_focusSearch = false;
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##search", "/ to search", m_searchFilter, sizeof(m_searchFilter));
        ImGui::Separator();
        if (params.empty()) {
            ImGui::TextWrapped("This effect has no configurable parameters.");
        } else {
            struct Category
            {
                const char* name;
                int sortOrder;
                std::vector<const EffectParamDesc*> items;
            };
            std::vector<Category> categories;

            auto getCategorySortOrder = [](const std::string& name) -> int {
                if (name == "Presets & Performance") return 0;
                if (name == "Exposure & Contrast") return 1;
                if (name == "Sharpening & Contrast" || name == "Sharpening") return 2;
                if (name == "Anti-Aliasing (FXAA)" || name == "Anti-Aliasing") return 3;
                if (name == "Artifact Protection" || name == "Protection") return 4;
                if (name == "Film Grain & Dither" || name == "Film Grain") return 5;
                if (name == "Color & Tone") return 6;
                if (name == "Color Grading" || name == "Color Grade") return 7;
                if (name == "Blending") return 8;
                if (name == "Debug") return 99;
                return 50; // General / Unknown
            };

            auto findOrAddCategory = [&](const char* name) -> Category& {
                for (auto& c : categories) {
                    if (std::string(c.name) == name) return c;
                }
                categories.push_back({.name = name, .sortOrder = getCategorySortOrder(name), .items = {}});
                return categories.back();
            };

            std::string searchStr(m_searchFilter);
            bool hasSearch = !searchStr.empty();

            auto containsIgnoreCase = [](const std::string& haystack, const std::string& needle) {
                if (needle.empty()) return true;
                auto result = std::ranges::search(haystack, needle, [](char ch1, char ch2) {
                    return std::tolower(static_cast<unsigned char>(ch1))
                           == std::tolower(static_cast<unsigned char>(ch2));
                });
                return !result.empty();
            };

            for (const auto& p : params) {
                if (hasSearch) {
                    if (!containsIgnoreCase(p.label, searchStr) && !containsIgnoreCase(p.key, searchStr)) continue;
                }

                const char* cat = "General";
                if (!p.category.empty()) {
                    cat = p.category.c_str();
                } else if (p.key.find("Preset") != std::string::npos)
                    cat = "Presets & Performance";
                else if (
                    p.key.find("Sharp") != std::string::npos || p.key.find("Cas") != std::string::npos
                    || p.key.find("Bilateral") != std::string::npos || p.key.find("Contrast") != std::string::npos)
                    cat = "Sharpening & Contrast";
                else if (
                    p.key.find("AA") != std::string::npos || p.key.find("Fxaa") != std::string::npos
                    || p.key.find("Smaa") != std::string::npos)
                    cat = "Anti-Aliasing";
                else if (
                    p.key.find("Edge") != std::string::npos || p.key.find("Guard") != std::string::npos
                    || p.key.find("BandPass") != std::string::npos || p.key.find("Extreme") != std::string::npos
                    || p.key.find("Shimmer") != std::string::npos || p.key.find("Clarity") != std::string::npos
                    || p.key.find("Despeckle") != std::string::npos || p.key.find("Fringe") != std::string::npos
                    || p.key.find("Checkerboard") != std::string::npos)
                    cat = "Artifact Protection";
                else if (
                    p.key.find("Grain") != std::string::npos || p.key.find("grain") != std::string::npos
                    || p.key.find("Dither") != std::string::npos)
                    cat = "Film Grain & Dither";
                else if (
                    p.key.find("Vibrance") != std::string::npos || p.key.find("Deband") != std::string::npos
                    || p.key.find("Tone") != std::string::npos || p.key.find("Specular") != std::string::npos
                    || p.key.find("Saturation") != std::string::npos)
                    cat = "Color & Tone";
                else if (
                    p.key.find("CDL") != std::string::npos || p.key.find("ST") != std::string::npos
                    || p.key.find("Temperature") != std::string::npos || p.key.find("Tint") != std::string::npos
                    || p.key.find("Gamma") != std::string::npos || p.key.find("Lift") != std::string::npos
                    || p.key.find("Clip") != std::string::npos)
                    cat = "Color Grading";
                else if (p.key.find("Blend") != std::string::npos)
                    cat = "Blending";
                else if (p.key.find("Debug") != std::string::npos)
                    cat = "Debug";

                findOrAddCategory(cat).items.push_back(&p);
            }

            // Sort categories logically from top to bottom
            std::ranges::sort(
                categories, [](const Category& a, const Category& b) { return a.sortOrder < b.sortOrder; });

            bool focusedFirst = false;
            for (auto& cat : categories) {
                if (cat.items.empty()) continue;
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                bool open = ImGui::CollapsingHeader(cat.name, ImGuiTreeNodeFlags_DefaultOpen);
                ImGui::PopStyleColor();
                if (!open) continue;
                ImGui::Indent(kCategoryIndent);
                for (const auto* p : cat.items) {
                    // Hide child params when their parent toggle is disabled. Quality gated params remain visible (grayed out) as UIX choice.
                    if (!p->parentKey.empty()) {
                        if (getUIParam(p->parentKey, selectedEffect) <= 0.5) {
                            continue;
                        }
                    }

                    ImGui::PushID(p->key.c_str());
                    if (m_justOpened && !focusedFirst) {
                        ImGui::SetKeyboardFocusHere();
                        focusedFirst = true;
                    }

                    bool paramDisabled =
                        hasQualityGating && (currentQuality > selectedEffect->minQualityForParam(p->key));
                    if (paramDisabled) ImGui::BeginDisabled();
                    drawParamWidget(p, selectedEffect);
                    if (paramDisabled) ImGui::EndDisabled();

                    // Smart tooltip uses custom description if provided, otherwise auto generate range/default info
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                        if (!p->tooltip.empty()) {
                            ImGui::SetTooltip("%s", p->tooltip.c_str());
                        } else {
                            std::string tip;
                            switch (p->type) {
                                case ParamType::Bool:
                                    tip = "Toggle\nDefault: " + std::string(p->defaultVal > 0.5 ? "On" : "Off");
                                    break;
                                case ParamType::Combo: {
                                    size_t defIdx = std::min(
                                        static_cast<size_t>(p->defaultVal),
                                        p->comboOptions.empty() ? 0 : p->comboOptions.size() - 1);
                                    const char* def =
                                        p->comboOptions.empty() ? "None" : p->comboOptions[defIdx].c_str();
                                    tip = "Options: " + std::to_string(p->comboOptions.size()) + "\nDefault: " + def;
                                    break;
                                }
                                case ParamType::Int:
                                    tip = "Range: " + std::to_string(static_cast<int>(p->minVal)) + " to "
                                          + std::to_string(static_cast<int>(p->maxVal))
                                          + "\nDefault: " + std::to_string(static_cast<int>(p->defaultVal));
                                    break;
                                case ParamType::Float:
                                case ParamType::FilePath:
                                default:
                                    tip = "Range: " + doubleToConfigString(p->minVal) + " to "
                                          + doubleToConfigString(p->maxVal)
                                          + "\nDefault: " + doubleToConfigString(p->defaultVal);
                                    break;
                            }
                            ImGui::SetTooltip("%s", tip.c_str());
                        }
                    }

                    ImGui::PopID();
                }
                ImGui::Unindent(kCategoryIndent);
            }
            m_justOpened = false;
        }
        ImGui::EndChild();
    }

} // namespace vkBasalt
