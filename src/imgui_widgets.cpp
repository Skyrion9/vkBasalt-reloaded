#include "imgui_widgets.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace vkBasalt
{
    namespace
    {
        // Arrow key steps for the item just submitted: only while it has keyboard focus and is not being dragged,
        // so the keys keep navigating otherwise.
        template<typename T>
        bool applyArrowKeySteps(T& val, T step)
        {
            if (!ImGui::IsItemFocused() || ImGui::IsItemActive()) return false;
            bool changed = false;
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                val -= step;
                changed = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                val += step;
                changed = true;
            }
            return changed;
        }
    } // namespace

    bool dragFloatWithArrowKeys(
        const char* label, float& val, float dragSpeed, float minVal, float maxVal, float step, const char* fmt)
    {
        bool changed = ImGui::DragFloat(label, &val, dragSpeed, minVal, maxVal, fmt);
        changed |= applyArrowKeySteps(val, step);
        if (changed) val = std::clamp(val, minVal, maxVal);
        return changed;
    }

    bool dragStepsWithArrowKeys(const char* label, float& val, float minVal, float maxVal, float step)
    {
        // Drags the number of the step. A float rounded after every frame would never leave its value.
        const int last = static_cast<int>(std::lround((maxVal - minVal) / step));
        int index      = std::clamp(static_cast<int>(std::lround((val - minVal) / step)), 0, last);
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f", minVal + static_cast<float>(index) * step);
        bool changed = ImGui::DragInt(label, &index, 0.05f, 0, last, text, ImGuiSliderFlags_NoInput);
        changed |= applyArrowKeySteps(index, 1);
        if (changed) val = minVal + static_cast<float>(std::clamp(index, 0, last)) * step;
        return changed;
    }

    bool dragIntWithArrowKeys(const char* label, int& val, float dragSpeed, int minVal, int maxVal, int step)
    {
        bool changed = ImGui::DragInt(label, &val, dragSpeed, minVal, maxVal);
        changed |= applyArrowKeySteps(val, step);
        if (changed) val = std::clamp(val, minVal, maxVal);
        return changed;
    }
} // namespace vkBasalt
