#include "imgui_widgets.hpp"

#include "imgui.h"

#include <algorithm>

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

    bool dragIntWithArrowKeys(const char* label, int& val, float dragSpeed, int minVal, int maxVal, int step)
    {
        bool changed = ImGui::DragInt(label, &val, dragSpeed, minVal, maxVal);
        changed |= applyArrowKeySteps(val, step);
        if (changed) val = std::clamp(val, minVal, maxVal);
        return changed;
    }
} // namespace vkBasalt
