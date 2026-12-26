#pragma once
#include <cstdint>
#include <optional>
#include <vector>

#include "vulkan_include.hpp"

namespace vkBasalt
{
    // Everything about the color of a Wayland surface: what its display can show, and who tells the compositor how to read the
    // image (its image description). A surface has exactly one such owner, a second one is a protocol error that ends the game:
    //
    // - The driver, for every swapchain color space except VK_COLOR_SPACE_PASS_THROUGH_EXT.
    // - Wine: newer Wayland drivers describe HDR surfaces themselves when they find VK_COLOR_SPACE_PASS_THROUGH_EXT among the
    //   surface's formats. KWin then applies the limits of KDE's HDR calibration, as for every description a Wine process makes.
    // - The layer, to get around those limits: it uses the description KWin itself prefers for the display, and encodes the
    //   image for exactly that (LogicalSwapchain::displayEncoded).
    //
    // Whether the layer may be the owner is decided once, when the surface is created. Wine is then kept from it through the
    // list of surface formats, the only thing it asks the driver before it decides. surfaceKey is the VkSurfaceKHR.

    // Brightness range of a display in the compositor's own units. Only the ratio of the two values means something to a
    // client: the compositor maps the reference white of the content to its own.
    struct SurfaceLuminance
    {
        float targetPeak     = 0.0f; // brightest level the display reaches
        float referenceWhite = 0.0f; // level SDR white is shown at
    };

    // Asks the compositor about the displays and waits for the answer, like the driver does when it lists the formats. The
    // surface is not on any display yet, so the best HDR display counts until the first images were shown.
    void surfaceCreated(uint64_t surfaceKey, void* display, void* surface, bool layerMayDescribe);
    void surfaceDestroyed(uint64_t surfaceKey);

    // Handles changes: the window moved to another display, or the display's settings changed. Never waits. Returns true once
    // when a change was stable for a moment, so dragging a brightness slider does not cause a rebuild per step.
    bool pollSurfaceColors();

    std::optional<SurfaceLuminance> getSurfaceLuminance(uint64_t surfaceKey);

    // Whether the display the surface is on is in HDR mode. Empty when the compositor doesn't tell.
    std::optional<bool> displayShowsHdr(uint64_t surfaceKey);

    // Whether the layer may describe this surface
    bool layerMayDescribe(uint64_t surfaceKey);
    // Removes the formats that make Wine describe a surface, keeping one for each kind of game
    void hideFormatsFromWine(std::vector<VkSurfaceFormatKHR>& formats);
    // Levels of the encoding the compositor prefers, if it is one we can write: BT.2020 with a 2.2 gamma
    std::optional<SurfaceLuminance> getDisplayEncoding(uint64_t surfaceKey);
    // Describes the surface with that encoding from its next commit on. The swapchain has to use
    // VK_COLOR_SPACE_PASS_THROUGH_EXT. A new surface has to be shown first, then it takes a few frames.
    void describeSurface(uint64_t surfaceKey);
    // Gives the surface back to the driver, before it creates a swapchain with another color space
    void undescribeSurface(uint64_t surfaceKey);
} // namespace vkBasalt
