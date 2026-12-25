#pragma once

#include "imgui.h"

namespace vkBasalt
{
    struct HdrStatus;

    // Texts that change all the time take exactly one line, so that nothing below moves. What does not fit shows on hover.
    void oneLine(const char* text, bool dimmed = false);

    // Text behind the widget submitted last. name is only for logTestText.
    void sliderNote(const char* name, const char* fmt, ...) IM_FMTARGS(2);

    // What a control of the AutoHDR tab does right now, or why it does nothing. Call right after the control.
    void drawHighlightNote(const HdrStatus& s);
    void drawPeakStabilityNote(const HdrStatus& s);
    void drawEyeNote(const HdrStatus& s);
    void drawMidtoneNote(const HdrStatus& s);
    void drawRollOffNote(const HdrStatus& s);
} // namespace vkBasalt
