// The part of the AutoHDR tab that shows what the HDR conversion does to the image at this moment.
#include "imgui_overlay.hpp"
#include "imgui_hdr_status.hpp"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "config.hpp"
#include "hdr_detect.hpp"
#include "hdr_output.hpp"
#include "layer_globals.hpp"
#include "logical_swapchain.hpp"
#include "test_hooks.hpp"

namespace vkBasalt
{
    namespace
    {
        constexpr ImVec4 kAverageColor{0.55f, 0.75f, 1.0f, 1.0f};
        constexpr ImVec4 kWhiteColor{0.95f, 0.95f, 0.95f, 1.0f};
        constexpr ImVec4 kTopColor{1.0f, 0.75f, 0.25f, 1.0f};
        constexpr ImVec4 kPeakColor{0.9f, 0.4f, 0.3f, 1.0f};

        // Less than this is nothing anybody can see
        constexpr float kVisibleNits = 0.5f;

        // These texts change all the time, so they take exactly one line whatever they say. Wrapping would move everything below
        // up and down. What does not fit is cut off at the edge and shown in full when hovered.
        void oneLine(const char* text, bool dimmed)
        {
            const bool cut = ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(text).x;
            if (dimmed)
                ImGui::TextDisabled("%s", text);
            else
                ImGui::TextUnformatted(text);
            if (cut && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
        }

        // name is only for logTestText
        void statusLine(const char* name, const char* fmt, ...) IM_FMTARGS(2);
        void statusLine(const char* name, const char* fmt, ...)
        {
            char text[256];
            va_list args;
            va_start(args, fmt);
            std::vsnprintf(text, sizeof(text), fmt, args);
            va_end(args);
            oneLine(text, false);
            logTestText(name, text);
        }
    } // namespace

    void sliderNote(const char* name, const char* fmt, ...)
    {
        char text[256];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(text, sizeof(text), fmt, args);
        va_end(args);
        // Behind the widget, or below it in a narrow window. Never decided by the text itself, see oneLine.
        constexpr float kUsualLength = 44.0f; // characters
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize("0").x * kUsualLength) ImGui::NewLine();
        oneLine(text, true);
        logTestText(name, text);
    }

    HdrStatus ImGuiOverlay::currentHdrStatus() const
    {
        if (!m_pSwapchain) return {};
        // The pass that is updated every frame, see QueuePresentKHR. The other one holds old values.
        const Effect* effect =
            g_effectsEnabled.load() ? m_pSwapchain->nitCalibrationEffect : m_pSwapchain->defaultHdrEffect.get();
        const HdrOutput* output = effect ? effect->getHdrOutput() : nullptr;
        return output ? output->status() : HdrStatus{};
    }

    void ImGuiOverlay::drawHdrStatus(const HdrStatus& s)
    {
        ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Right now");
        if (!s.ready) {
            ImGui::TextDisabled("Waiting for the first measurement...");
            return;
        }

        if (!s.measured) {
            statusLine("HDR game", "Game: not measured, Adaptive Scene Analysis is off");
        } else {
            statusLine(
                "HDR game", "Game: %.0f nits on average, the brightest 1%% starts at %.0f nits", s.average, s.p99);
        }
        if (s.passthrough) {
            if (std::abs(s.eyeExposure) < 0.01f)
                statusLine("HDR image", "Image: shown as the game made it");
            else
                statusLine("HDR image", "Image: %.2f times as bright as the game made it", std::exp2(s.eyeExposure));
            if (s.measured) drawHdrHistory(s);
            return;
        }
        if (s.measured) {
            if (std::abs(s.stops) < 0.05f)
                statusLine("HDR scene", "Scene: as bright as mid grey");
            else
                statusLine(
                    "HDR scene", "Scene: %.1f stops %s than mid grey", std::abs(s.stops),
                    s.stops < 0.0f ? "darker" : "brighter");
        }

        const float lift = s.white / s.whitePoint;
        if (s.nativeHdr) {
            constexpr float kReferenceWhite = 203.0f; // SDR_WHITE_LINEAR in hdr_output.h
            statusLine(
                "HDR white", "White: %.0f nits x %.2f lift = %.0f nits, the game's image gets %.2f times as bright",
                s.whitePoint, lift, s.white, s.white / kReferenceWhite);
        } else {
            const bool automatic = m_pConfig->getOption<float>(kWhitePointKey, 0.0f) <= 0.0f;
            statusLine(
                "HDR white", "White: %.0f nits (%s) x %.2f lift = %.0f nits", s.whitePoint,
                automatic ? "automatic" : "manual", lift, s.white);
            const float headroom = s.peak - s.white;
            if (headroom < kVisibleNits)
                statusLine(
                    "HDR highlights", "Highlights: no room left, white is at the display's peak of %.0f nits", s.peak);
            else
                statusLine(
                    "HDR highlights", "Highlights: +%.0f of %.0f possible nits, white shows at %.0f of %.0f nits",
                    s.highlights, headroom, s.shownWhite, s.peak);
        }
        if (s.measured) drawHdrHistory(s);
    }

    void ImGuiOverlay::drawHdrHistory(const HdrStatus& s)
    {
        HdrHistory& h    = m_hdrHistory;
        const double now = ImGui::GetTime();
        // Old values say nothing after a pause or a change of the mode
        if (now - h.lastTime > 0.5 || h.passthrough != s.passthrough) {
            h.count    = 0;
            h.lastTime = now - HdrHistory::kInterval;
        }
        h.passthrough = s.passthrough;
        const HdrHistory::Sample current{
            .average = s.average, .white = s.white, .top = s.nativeHdr ? s.p99 : s.shownWhite};
        for (; now - h.lastTime >= HdrHistory::kInterval; h.lastTime += HdrHistory::kInterval) {
            h.samples[h.next] = current;
            h.next            = (h.next + 1) % HdrHistory::kSamples;
            h.count           = std::min(h.count + 1, HdrHistory::kSamples);
        }

        float highest = s.peak;
        for (size_t age = 0; age < h.count; age++)
            highest = std::max({highest, h.at(age).average, h.at(age).white, h.at(age).top});

        const ImVec2 size(
            std::min(ImGui::GetContentRegionAvail().x, 600.0f * m_uiScale), ImGui::GetTextLineHeight() * 5.0f);
        const ImVec2 low = ImGui::GetCursorScreenPos();
        const ImVec2 high(low.x + size.x, low.y + size.y);
        ImGui::InvisibleButton("##hdr_history", size);
        const bool hovered = ImGui::IsItemHovered();

        // The names stand at the right, where the lines end, with the value of this moment. The width fits every value, so
        // that the graph does not change its size.
        const char* topName    = s.nativeHdr ? "Brightest 1%" : "Highlights";
        const float gap        = ImGui::CalcTextSize("0").x * 0.5f;
        const float labelWidth = std::max(ImGui::CalcTextSize(topName).x, ImGui::CalcTextSize("Display peak").x)
                                 + ImGui::CalcTextSize(" 00000").x + 2.0f * gap;
        const float right      = std::max(high.x - labelWidth, low.x + size.x * 0.3f);
        const float plotWidth  = right - low.x;

        // The square root spreads dark levels, where the average is
        const auto yOf = [&](float nits) {
            return high.y - std::sqrt(std::max(nits, 0.0f) / (highest * 1.1f)) * size.y;
        };
        const auto xOf = [&](size_t age) {
            return right - static_cast<float>(age) / static_cast<float>(HdrHistory::kSamples - 1) * plotWidth;
        };

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(low, high, true);
        draw->AddRectFilled(low, high, ImGui::GetColorU32(ImGuiCol_FrameBg));
        draw->AddLine(ImVec2(low.x, yOf(s.peak)), ImVec2(right, yOf(s.peak)), ImGui::GetColorU32(kPeakColor));
        draw->AddText(
            ImVec2(low.x + gap, high.y - ImGui::GetTextLineHeight()), ImGui::GetColorU32(ImGuiCol_TextDisabled),
            "10 s");
        std::array<ImVec2, HdrHistory::kSamples> points;
        const auto drawLine = [&](float HdrHistory::Sample::* level, const ImVec4& color) {
            for (size_t age = 0; age < h.count; age++)
                points[age] = ImVec2(xOf(age), yOf(h.at(age).*level));
            draw->AddPolyline(
                points.data(), static_cast<int>(h.count), ImGui::GetColorU32(color), ImDrawFlags_None, 1.5f);
        };
        drawLine(&HdrHistory::Sample::average, kAverageColor);
        drawLine(&HdrHistory::Sample::top, kTopColor);
        if (!s.passthrough) drawLine(&HdrHistory::Sample::white, kWhiteColor);

        // From top to bottom like the lines, equal ones in this order. Close lines push their names apart.
        struct Label
        {
            const char* name;
            float nits;
            ImVec4 color;
        };
        std::array<Label, 4> labels{};
        size_t labelCount    = 0;
        labels[labelCount++] = {"Display peak", s.peak, kPeakColor};
        labels[labelCount++] = {topName, current.top, kTopColor};
        if (!s.passthrough) labels[labelCount++] = {"White", current.white, kWhiteColor};
        labels[labelCount++] = {"Average", current.average, kAverageColor};
        std::stable_sort(labels.begin(), labels.begin() + labelCount, [](const Label& a, const Label& b) {
            return a.nits > b.nits;
        });
        const float lineHeight = ImGui::GetTextLineHeight();
        float nextFree         = low.y;
        for (size_t i = 0; i < labelCount; i++) {
            const float lowest = high.y - static_cast<float>(labelCount - i) * lineHeight; // leaves room for the others
            const float y      = std::max(std::min(yOf(labels[i].nits) - lineHeight * 0.5f, lowest), nextFree);
            nextFree           = y + lineHeight;
            char text[48];
            std::snprintf(text, sizeof(text), "%s %.0f", labels[i].name, labels[i].nits);
            draw->AddText(ImVec2(right + gap, y), ImGui::GetColorU32(labels[i].color), text);
        }
        draw->PopClipRect();

        if (!hovered || h.count == 0) return;
        const float fromRight = std::clamp((right - ImGui::GetMousePos().x) / plotWidth, 0.0f, 1.0f);
        const auto age        = static_cast<size_t>(fromRight * static_cast<float>(HdrHistory::kSamples - 1) + 0.5f);
        if (age >= h.count) return;
        const HdrHistory::Sample& sample = h.at(age);
        ImGui::BeginTooltip();
        ImGui::Text("%.1f s ago", static_cast<double>(age) * HdrHistory::kInterval);
        ImGui::Text("Average: %.0f nits", sample.average);
        if (!s.passthrough) ImGui::Text("White after the lift: %.0f nits", sample.white);
        ImGui::Text("%s: %.0f nits", topName, sample.top);
        ImGui::EndTooltip();
    }

    void ImGuiOverlay::drawSpeedNote(const HdrStatus& s)
    {
        // The average is the adapted one, so it moves for as long as the adaptation follows the scene
        constexpr size_t kBack = 6; // samples, 0.3 s
        const HdrHistory& h    = m_hdrHistory;
        if (!s.ready || !s.measured) return;
        if (h.count <= kBack) return sliderNote("Adaptation Speed", "...");
        const float before = std::max(h.at(kBack).average, 0.01f);
        const float ratio  = h.at(0).average / before;
        const char* state  = ratio > 1.03f   ? "following a brighter scene"
                             : ratio < 0.97f ? "following a darker scene"
                                             : "settled";
        sliderNote("Adaptation Speed", "%s%s", state, s.passthrough ? " (only changes the metadata)" : "");
    }

    void drawHighlightNote(const HdrStatus& s)
    {
        constexpr const char* kName = "Highlight Expansion";
        if (s.nativeHdr) return sliderNote(kName, "only for SDR games");
        if (!s.ready) return;
        if (s.highlightStrength <= 0.0f)
            sliderNote(kName, "off");
        else if (s.peak - s.white < kVisibleNits)
            sliderNote(kName, "no effect now: white is already at the peak");
        else
            sliderNote(kName, "+%.0f nits on white now", s.highlights);
    }

    void drawPeakStabilityNote(const HdrStatus& s)
    {
        constexpr const char* kName = "Peak Stability";
        if (s.nativeHdr) return sliderNote(kName, "only for SDR games");
        if (!s.ready) return;
        if (s.highlightStrength <= 0.0f)
            sliderNote(kName, "no effect: Highlight Expansion is off");
        else if (s.peak - s.white < kVisibleNits)
            sliderNote(kName, "no effect now: white is already at the peak");
        else if (s.usedStops <= 0.0f)
            sliderNote(
                kName, "no effect now: starts %.1f stops brighter than %s", -s.usedStops,
                s.eyeAdaptation > 0.0f ? "what the eye is used to" : "this scene");
        else
            sliderNote(
                kName, "takes %.0f%% off the highlights now (%.0f%% at 0.00)", s.highlightReduction * 100.0f,
                s.possibleReduction * 100.0f);
    }

    void drawEyeNote(const HdrStatus& s)
    {
        constexpr const char* kName = "Eye Adaptation";
        if (!s.ready) return;
        if (s.eyeAdaptation <= 0.0f) return sliderNote(kName, "off");
        if (std::abs(s.eyeExposure) < 0.05f)
            sliderNote(kName, "normal exposure");
        else
            sliderNote(kName, "%+.1f stops %s", s.eyeExposure, s.eyeExposure > 0.0f ? "for the dark" : "against glare");
    }

    void drawMidtoneNote(const HdrStatus& s)
    {
        constexpr const char* kName = "Midtone Bias Range";
        if (!s.ready) return;
        if (s.passthrough)
            sliderNote(kName, "only for Manual Calibration");
        else if (s.midtoneRange <= 0.0f)
            sliderNote(kName, "off");
        else if (!s.nativeHdr && s.white > s.peak + kVisibleNits)
            sliderNote(
                kName, "+%.0f%% now, bright tones get less to stay below %.0f nits",
                (s.white / s.whitePoint - 1.0f) * 100.0f, s.peak);
        else
            sliderNote(kName, "+%.0f%% now", (s.white / s.whitePoint - 1.0f) * 100.0f);
    }

    void drawRollOffNote(const HdrStatus& s)
    {
        if (!s.ready || s.gamePeak <= 0.0f) return;
        if (s.gamePeak > s.peak * 1.01f)
            sliderNote("Bright Highlights", "fits up to %.0f nits into %.0f now", s.gamePeak, s.peak);
        else
            sliderNote("Bright Highlights", "no effect now: the game stays below %.0f nits", s.peak);
    }
} // namespace vkBasalt
