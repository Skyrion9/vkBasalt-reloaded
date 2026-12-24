#pragma once
#include <string>
#include <cstdint>

namespace vkBasalt
{
    void initWaylandInput(void* display_ptr, void* surface_ptr = nullptr);
    void initWaylandPointerOnly(void* display_ptr, void* surface_ptr = nullptr);
    bool updateWaylandPointerImGuiIO(float scale);
    void ensureWaylandRegistryBound();
    void updateWaylandImGuiIO(float scale);

    // Event based input for Wayland (avoids layout/keysym issues)
    void feedWaylandKeyEventsToImGui();
    bool wasSlashTypedWayland();

    float getWaylandUIScale();
    // Swapchain pixels per surface coordinate for a swapchain swapchainWidth pixels wide, from the outputs' physical
    // and logical sizes (fractional scaling). 0 until the compositor has reported them.
    float getWaylandPointerScale(float swapchainWidth);
    // With the last Wayland surface. The next present opens them again.
    void closeWaylandOutputs();
    float consumeWaylandMouseWheel();
    bool isWaylandInputActive();
    bool isWaylandPointerActive();
    void shutdownWaylandInput();
    void clearWaylandInputQueues();
    uint32_t convertToKeySymWayland(const std::string& key);
    bool isKeyPressedWayland(uint32_t ks);
} // namespace vkBasalt
