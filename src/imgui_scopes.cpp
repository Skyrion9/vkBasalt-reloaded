#include "imgui_overlay.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

#include "frame_analyzer.hpp"
#include "layer_globals.hpp"
#include "logical_swapchain.hpp"
#include "test_hooks.hpp"

namespace vkBasalt
{
    namespace
    {
        constexpr ImU32 kGridColor  = IM_COL32(255, 255, 255, 50);
        constexpr ImU32 kLabelColor = IM_COL32(210, 210, 210, 255);
        constexpr ImU32 kWhiteLine  = IM_COL32(242, 242, 242, 190);
        constexpr ImU32 kPeakLine   = IM_COL32(230, 102, 77, 230); // the display peak of the graph on the Picture page

        void drawLabel(ImDrawList* draw, ImVec2 at, ImU32 color, const char* text)
        {
            const ImVec2 size = ImGui::CalcTextSize(text);
            draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), IM_COL32(0, 0, 0, 150));
            draw->AddText(at, color, text);
        }

        // Lines at round levels, plus white and the display's peak. The levels go up in the waveform and right in the histogram.
        void drawScale(const FrameAnalyzer::Axis& axis, ImVec2 low, ImVec2 high, bool levelsGoUp)
        {
            ImDrawList* draw       = ImGui::GetWindowDrawList();
            const float lineHeight = ImGui::GetTextLineHeight();
            const auto drawLine    = [&](float level, ImU32 color, ImU32 labelColor, const char* label, bool atFarEnd) {
                const float position = axis.position(level);
                const ImVec2 size    = ImGui::CalcTextSize(label);
                if (levelsGoUp) {
                    const float y = high.y - position * (high.y - low.y);
                    draw->AddLine(ImVec2(low.x, y), ImVec2(high.x, y), color);
                    const float x = atFarEnd ? high.x - size.x - 2.0f : low.x + 2.0f;
                    drawLabel(draw, ImVec2(x, std::clamp(y, low.y, high.y - lineHeight)), labelColor, label);
                } else {
                    const float x = low.x + position * (high.x - low.x);
                    draw->AddLine(ImVec2(x, low.y), ImVec2(x, high.y), color);
                    // The last label is moved in from the edge, one right before it has no room
                    if (!atFarEnd && level < axis.topNits && x + size.x > high.x - ImGui::CalcTextSize("00000").x)
                        return;
                    // White and peak are close together on small displays, so their labels are on different lines
                    const float y = atFarEnd ? low.y + (color == kPeakLine ? 0.0f : lineHeight) : high.y - lineHeight;
                    drawLabel(draw, ImVec2(std::clamp(x + 2.0f, low.x, high.x - size.x), y), labelColor, label);
                }
            };
            char text[32];
            if (!axis.isHdr()) {
                for (const float percent : {5.0f, 20.0f, 50.0f, 100.0f}) {
                    std::snprintf(text, sizeof(text), "%.0f%%", percent);
                    drawLine(percent, kGridColor, kLabelColor, text, false);
                }
                return;
            }
            for (const float nits : {1.0f, 10.0f, 100.0f, 1000.0f, 4000.0f}) {
                if (nits > axis.topNits) break;
                std::snprintf(text, sizeof(text), "%.0f", nits);
                drawLine(nits, kGridColor, kLabelColor, text, false);
            }
            std::snprintf(text, sizeof(text), "SDR white %.0f", axis.whiteNits);
            drawLine(axis.whiteNits, kWhiteLine, kLabelColor, text, true);
            if (axis.peakNits < axis.topNits) {
                std::snprintf(text, sizeof(text), "peak %.0f", axis.peakNits);
                drawLine(axis.peakNits, kPeakLine, kPeakLine, text, true);
            }
        }

        // Where pure colors of an SDR game are at the brightness of SDR white
        void drawColorMarks(const FrameAnalyzer::Axis& axis, ImVec2 low, ImVec2 high)
        {
            struct Mark
            {
                const char* name;
                float r, g, b;
                ImU32 color;
            };
            static constexpr std::array<Mark, 6> kMarks{{
                {"R", 1, 0, 0, IM_COL32(255, 90, 90, 255)},
                {"Y", 1, 1, 0, IM_COL32(240, 240, 90, 255)},
                {"G", 0, 1, 0, IM_COL32(90, 240, 90, 255)},
                {"C", 0, 1, 1, IM_COL32(90, 240, 240, 255)},
                {"B", 0, 0, 1, IM_COL32(120, 140, 255, 255)},
                {"M", 1, 0, 1, IM_COL32(240, 100, 240, 255)},
            }};
            ImDrawList* draw  = ImGui::GetWindowDrawList();
            const ImVec2 size = ImVec2(high.x - low.x, high.y - low.y);
            const ImVec2 middle(low.x + size.x * 0.5f, low.y + size.y * 0.5f);
            draw->AddLine(ImVec2(middle.x, low.y), ImVec2(middle.x, high.y), kGridColor);
            draw->AddLine(ImVec2(low.x, middle.y), ImVec2(high.x, middle.y), kGridColor);
            for (const Mark& mark : kMarks) {
                const auto [x, y] = axis.chroma(mark.r, mark.g, mark.b);
                const ImVec2 at(low.x + x * size.x, low.y + y * size.y);
                draw->AddLine(middle, at, kGridColor);
                draw->AddCircle(at, 5.0f, mark.color, 0, 1.5f);
                const ImVec2 text = ImGui::CalcTextSize(mark.name);
                // Outside the circle, seen from the middle
                const float side = at.x < middle.x ? -text.x - 8.0f : 8.0f;
                drawLabel(
                    draw,
                    ImVec2(
                        std::clamp(at.x + side, low.x, high.x - text.x),
                        std::clamp(at.y - text.y * 0.5f, low.y, high.y - text.y)),
                    mark.color, mark.name);
            }
        }

        void levelText(char (&text)[160], const FrameAnalyzer::Axis& axis, const FrameAnalyzer::Levels& levels)
        {
            const char* unit = axis.isHdr() ? "nits" : "% of white";
            std::snprintf(
                text, sizeof(text), "Average %.1f %s, brightest 1%% from %.0f %s, highest %.0f %s", levels.average,
                unit, levels.bright, unit, levels.highest, unit);
        }
    } // namespace

    void ImGuiOverlay::drawScopes()
    {
        ImGui::Checkbox("Scopes", &s_showScopes);
        logTestWidget("Scopes");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup))
            ImGui::SetTooltip(
                "Waveform, histogram and vectorscope. They cost GPU time only while they are shown here.");
        if (!s_showScopes) return;
        m_scopesDrawn = true;
        // While this is recent, the chain gets an analyzer and keeps the images it needs, see scopesActivelyViewed
        g_scopesLastViewedFrame.store(g_globalFrameCounter.load(std::memory_order_relaxed), std::memory_order_relaxed);

        int source            = g_scopeSource.load();
        const auto drawSource = [&](const char* label, int value, const char* tooltip) {
            if (ImGui::RadioButton(label, source == value)) g_scopeSource.store(source = value);
            logTestWidget(label);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup)) ImGui::SetTooltip("%s", tooltip);
        };
        ImGui::SameLine();
        ImGui::TextUnformatted("of the");
        ImGui::SameLine();
        drawSource(
            "Output", ScopeSourceOutput,
            "The finished image, as it is sent to the display: after all effects and the HDR conversion.\n"
            "This overlay and overlays of other programs are not in it.\n"
            "With HDR output the scale is in nits, relative to your desktop's SDR white like all values of this tab.");
        ImGui::SameLine();
        drawSource(
            "Game", ScopeSourceGame,
            "The image as the game made it, before all effects.\n"
            "An SDR game is shown at the brightness it would have without Auto HDR, on the same scale as the output.");

        // All three in one row, and enough room below for the settings
        const float width = (ImGui::GetContentRegionAvail().x - 2.0f * ImGui::GetStyle().ItemSpacing.x) / 3.0f;
        const float side  = std::max(
            std::min({width, ImGui::GetContentRegionAvail().y * 0.3f, kScopeMaxSize * m_uiScale}), kScopeMinSize);

        FrameAnalyzer* analyzer = nullptr;
        for (const auto& pass : m_pSwapchain->computePasses)
            if ((analyzer = pass->asFrameAnalyzer())) break;
        if (!analyzer) {
            // After a rebuild, or when the scopes are opened for the first time
            if (!m_pSwapchain->forceSwapchainRebuild) g_triggerSoftReload = true;
            // Same height as the scopes, so that nothing below moves
            ImGui::TextDisabled("Starting...");
            ImGui::Dummy(ImVec2(side, side + ImGui::GetTextLineHeightWithSpacing()));
            return;
        }
        if (!analyzer->isEnabled()) analyzer->setEnabled(true);

        if (!m_scopeTexturesRegistered || static_cast<void*>(analyzer) != m_lastAnalyzerPtr) {
            invalidateScopeTextures(); // those of the previous analyzer
            for (int i = 0; i < FrameAnalyzer::SCOPE_COUNT; i++)
                m_scopeTextureIDs[i] = (ImTextureID) ImGui_ImplVulkan_AddTexture(
                    analyzer->getScopeSampler(), analyzer->getScopeImageView(static_cast<FrameAnalyzer::ScopeType>(i)),
                    VK_IMAGE_LAYOUT_GENERAL);
            m_scopeTexturesRegistered = true;
            m_lastAnalyzerPtr         = static_cast<void*>(analyzer);
        }

        const FrameAnalyzer::Axis& axis     = analyzer->axis();
        const FrameAnalyzer::Levels& levels = analyzer->levels();
        char text[160]                      = "Waiting for the first measurement...";
        if (levels.ready) {
            levelText(text, axis, levels);
            logTestText("Scope levels", text);
        }
        ImGui::TextUnformatted(text);

        const auto drawScope = [&](const char* title, const char* tooltip, FrameAnalyzer::ScopeType type,
                                   auto drawMarks) {
            ImGui::BeginGroup();
            ImGui::TextUnformatted(title);
            ImGui::Image(m_scopeTextureIDs[type], ImVec2(side, side));
            const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
            drawMarks(low, high);
            ImGui::EndGroup();
        };
        drawScope(
            "Waveform",
            "Left to right as in the image, brightness from the bottom to the top.\n"
            "The brighter a spot here, the more pixels of that column have this brightness.",
            FrameAnalyzer::WAVEFORM, [&](ImVec2 low, ImVec2 high) { drawScale(axis, low, high, true); });
        ImGui::SameLine();
        drawScope(
            "Histogram",
            "How many pixels have which brightness, dark on the left. White line: brightness, colors: the three "
            "channels.",
            FrameAnalyzer::HISTOGRAM, [&](ImVec2 low, ImVec2 high) { drawScale(axis, low, high, false); });
        ImGui::SameLine();
        drawScope(
            "Vectorscope",
            "Colors: the direction is the hue, the distance from the middle the saturation. Grey is in the middle.\n"
            "The circles are the pure colors of SDR at the brightness of SDR white.",
            FrameAnalyzer::VECTORSCOPE, [&](ImVec2 low, ImVec2 high) { drawColorMarks(axis, low, high); });
    }
} // namespace vkBasalt
