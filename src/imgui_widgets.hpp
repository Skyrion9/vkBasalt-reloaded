#pragma once

namespace vkBasalt
{
    // Drag widgets the overlay uses for every numeric setting. Besides dragging and Ctrl+click typing, the left and
    // right arrow keys move the value by step while the widget has keyboard focus (and is not being dragged), which
    // gives controller and keyboard navigation fine steps. On change the value is clamped to [minVal, maxVal] and
    // true is returned. They add no items of their own, so ImGui::IsItemHovered and BeginPopupContextItem called
    // afterwards still refer to the drag widget.
    bool dragFloatWithArrowKeys(
        const char* label, float& val, float dragSpeed, float minVal, float maxVal, float step, const char* fmt);
    // Only the values minVal + n * step
    bool dragStepsWithArrowKeys(const char* label, float& val, float minVal, float maxVal, float step);
    bool dragIntWithArrowKeys(const char* label, int& val, float dragSpeed, int minVal, int maxVal, int step);
} // namespace vkBasalt
