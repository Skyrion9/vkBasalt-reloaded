#pragma once
#include <cstdint>
#include <optional>

namespace vkBasalt
{
    // Brightness range the compositor prefers for a surface, in the compositor's own units. Only the ratio of the two values
    // means something to a client: the compositor maps the reference white of the content to its own.
    struct SurfaceLuminance
    {
        float targetPeak     = 0.0f; // brightest level the display reaches
        float referenceWhite = 0.0f; // level SDR white is shown at
    };

    // Asks the compositor (color-management-v1) about the display a surface is on, and keeps listening: moving the window to
    // another monitor or changing the display settings updates the answer. Nothing here ever waits for the compositor, so it is
    // safe on Wine's display connection. surfaceKey is the VkSurfaceKHR.
    void watchSurfaceLuminance(uint64_t surfaceKey, void* display, void* surface);
    void unwatchSurfaceLuminance(uint64_t surfaceKey);

    // Handles the answers that arrived. Returns true once when a value changed and stayed the same for a moment, so dragging a
    // brightness slider or a dimming animation does not cause a rebuild per step.
    bool pollSurfaceLuminance();

    std::optional<SurfaceLuminance> getSurfaceLuminance(uint64_t surfaceKey);
} // namespace vkBasalt
