#pragma once

#include <cstdint>
#include <string>

namespace vkBasalt
{
    uint32_t convertToKeySym(const std::string& key);
    // Refreshes the key state, once per frame before any isKeyPressed call.
    void updateKeyState();
    bool isKeyPressed(uint32_t ks);
    bool isWaylandBackend();
    void setInputBackend(bool wayland);
} // namespace vkBasalt
