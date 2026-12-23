#include "imgui_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

#define VK_USE_PLATFORM_WAYLAND_KHR
#include "config.hpp"
#include "keyboard_input_x11.hpp"
#include "layer_globals.hpp"
#include "logger.hpp"
#include "logical_swapchain.hpp"

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
#include "keyboard_input_wayland.hpp"
#endif

#include "imgui.h"

// ImGuiOverlay input and scale handling: which backend (Wayland or X11) feeds keys and the pointer to ImGui each
// frame, and the cursor, UI and font scales detected from the display.
namespace vkBasalt
{
    // Static cache for resolved scales. Survives overlay destruction/recreation during swapchain rebuilds. Once a valid scale is detected or explicitly set by the user.
    static float s_cachedCursorScale = -1.0f;
    // Auto detected display scale shared by UI Scale and Font Scale, and whether it came from the config guesses
    // rather than the live display sizes.
    static float s_cachedAutoScale      = -1.0f;
    static bool s_cachedAutoProvisional = true;

    void ImGuiOverlay::resolveScales()
    {
        // Scale detection helper (always available, not tied to context creation)
        bool usedLiveScale = false;
        auto detectScale   = [&]() -> float {
            float s = 1.0f;
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
            if (getenv("WAYLAND_DISPLAY") && isWaylandInputActive()) {
                // Swapchain pixels per logical unit: 1.25 for a 4K game on a 125% output, 1.0 for a game the
                // compositor upscales from logical size. Falls back to the config guesses until the sizes arrive.
                const float live =
                    m_pSwapchain ? getWaylandPointerScale(static_cast<float>(m_pSwapchain->imageExtent.width)) : 0.0f;
                usedLiveScale = live > 0.0f;
                s             = usedLiveScale ? live : getWaylandUIScale();
            }
            if (s <= 1.001f) {
                float x11s = getX11UIScale();
                if (x11s > s) s = x11s;
            }
#else
            s = getX11UIScale();
#endif
            return (s >= kMinScale) ? s : 1.0f;
        };

        // Resolve a scale value: explicit config > cached > auto-detect > fallback. Caches the result so it survives overlay destruction during swapchain rebuilds.
        auto resolveScale = [&](float configVal, float& cache, float fallback) -> float {
            if (configVal > 0.0f) {
                cache = configVal;
                return configVal;
            }
            if (cache > 0.0f) {
                return cache;
            }
            float detected = detectScale();
            cache          = (detected > 0.0f) ? detected : fallback;
            return cache;
        };

        // Resolve scales always (each new overlay instance needs correct values, regardless of whether the ImGui context already exists)
        auto cursorCfg = m_pConfig->getOption<float>("cursorScale", -1.0f);
        if (cursorCfg < 0.0f) cursorCfg = m_pConfig->getOption<float>("overlayScale", 0.0f); // backward compat
        m_cursorScale         = resolveScale(cursorCfg, s_cachedCursorScale, 1.0f);
        m_cursorScaleExplicit = cursorCfg > 0.0f;
        Logger::debug("cursorScale: " + std::to_string(m_cursorScale));

        // UI Scale and Font Scale share one auto detected display scale. Explicit values are never cached into it,
        // so setting either back to 0 returns to detection.
        auto uiCfg     = m_pConfig->getOption<float>("uiScale", 0.0f);
        auto fontCfg   = m_pConfig->getOption<float>("fontScale", 0.0f);
        auto autoScale = [&]() -> float {
            if (s_cachedAutoScale <= 0.0f) {
                usedLiveScale           = false;
                s_cachedAutoScale       = detectScale();
                s_cachedAutoProvisional = !usedLiveScale;
            }
            return s_cachedAutoScale;
        };
        m_uiScale = uiCfg > 0.0f ? uiCfg : autoScale();
        // Font Scale multiplies on top of UI Scale. Auto follows the display scale (1.25 at 125%) but never goes
        // below the long standing default of 1.1, so unscaled displays keep today's text size.
        m_fontScale = fontCfg > 0.0f ? fontCfg : std::max(kDefaultFontScale, autoScale());
        // Detected without the live display sizes, the auto value may be wrong; updateInput corrects it once.
        m_scaleProvisional = (uiCfg <= 0.0f || fontCfg <= 0.0f) && s_cachedAutoProvisional;
        Logger::debug("uiScale: " + std::to_string(m_uiScale) + " fontScale: " + std::to_string(m_fontScale));
    }

    void ImGuiOverlay::updateInput(uint32_t width, uint32_t height)
    {
        ImGuiIO& io    = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
        io.DeltaTime   = 1.0f / 60.0f;

        // Pin X11 queries to this swapchain's surface window. CEF front ends create surfaces for the
        // browser host and the game window. initX11Input records whichever came last.
        if (m_pSwapchain) {
            setX11InputTarget(m_pSwapchain->surfaceDisplay, m_pSwapchain->surfaceWindow);
        }

        bool waylandKeys    = false;
        bool waylandPointer = false;
        bool x11Available   = isX11PointerAvailable();
        bool x11Surface     = m_pSwapchain && m_pSwapchain->surfaceWindow != nullptr;
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
        if (getenv("WAYLAND_DISPLAY") && isWaylandInputActive()) {
            waylandKeys = true;
            // The swapchain's surface decides the pointer source. A known X11 surface must not be
            // overridden by stale Wayland pointer state from a CEF/launcher surface.
            // If there is no X server to fall back on, use Wayland even without a pointer enter yet.
            if (x11Surface) {
                waylandPointer = false;
            } else {
                waylandPointer = isWaylandPointerActive() || !x11Available;
            }
        }
#endif

        static bool s_loggedInputRoute = false;
        if (!s_loggedInputRoute) {
            Logger::debug(
                std::string("input route: waylandKeys=") + (waylandKeys ? "1" : "0")
                + " waylandPointer=" + (waylandPointer ? "1" : "0") + " x11Available=" + (x11Available ? "1" : "0")
                + " surfaceWindow=" + (m_pSwapchain && m_pSwapchain->surfaceWindow ? "set" : "null")
                + " DISPLAY=" + (getenv("DISPLAY") ? getenv("DISPLAY") : "unset"));
            s_loggedInputRoute = true;
        }

        if (m_isOpen) {
            if (waylandKeys) {
                // Event-based: feed queued key events directly to ImGui
                feedWaylandKeyEventsToImGui();
                if (wasSlashTypedWayland()) m_focusSearch = true;

                if (isKeyPressedWayland(0xFF55) || (isKeyPressedWayland(0xFFE1) && isKeyPressedWayland(0xFF52)))
                    io.MouseWheel += 1.0f; // PageUp or Shift+Up
                if (isKeyPressedWayland(0xFF56) || (isKeyPressedWayland(0xFFE1) && isKeyPressedWayland(0xFF54)))
                    io.MouseWheel -= 1.0f; // PageDown or Shift+Down
            } else {
                auto checkKey = [&](uint32_t keysym) -> bool { return isKeyPressedX11(keysym); };
                io.AddKeyEvent(ImGuiKey_Tab, checkKey(0xFF09));
                io.AddKeyEvent(ImGuiKey_LeftArrow, checkKey(0xFF51));
                io.AddKeyEvent(ImGuiKey_UpArrow, checkKey(0xFF52));
                io.AddKeyEvent(ImGuiKey_RightArrow, checkKey(0xFF53));
                io.AddKeyEvent(ImGuiKey_DownArrow, checkKey(0xFF54));
                io.AddKeyEvent(ImGuiKey_Space, checkKey(0x0020));
                io.AddKeyEvent(ImGuiKey_Enter, checkKey(0xFF0D));
                io.AddKeyEvent(ImGuiKey_Escape, checkKey(0xFF1B));
                io.AddKeyEvent(ImGuiKey_Backspace, checkKey(0xFF08));
                io.AddKeyEvent(ImGuiKey_Delete, checkKey(0xFFFF));
                io.AddKeyEvent(ImGuiKey_Home, checkKey(0xFF50));
                io.AddKeyEvent(ImGuiKey_End, checkKey(0xFF57));
                io.AddKeyEvent(ImGuiKey_PageUp, checkKey(0xFF55));
                io.AddKeyEvent(ImGuiKey_PageDown, checkKey(0xFF56));
                io.AddKeyEvent(ImGuiKey_Pause, checkKey(0xFF13));
                io.AddKeyEvent(ImGuiKey_LeftShift, checkKey(0xFFE1));
                io.AddKeyEvent(ImGuiKey_RightShift, checkKey(0xFFE2));
                io.AddKeyEvent(ImGuiKey_LeftCtrl, checkKey(0xFFE3));
                io.AddKeyEvent(ImGuiKey_RightCtrl, checkKey(0xFFE4));
                // Alt is left out on purpose: ImGui takes its press and release as "toggle the menu layer" and closes
                // the text field being edited. Many games need Alt held to free the cursor, so it is released right
                // after clicking into a field. The overlay has no menu bar and no Alt shortcuts.
                for (int i = 0; i < 26; i++) {
                    bool down = checkKey(0x0061 + i);
                    io.AddKeyEvent(static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_A) + i), down);
                }
                static bool prevSearch = false;
                bool searchDown        = checkKey(0x002F) || checkKey(0x0066);
                if (searchDown && !prevSearch) m_focusSearch = true;
                prevSearch      = searchDown;
                bool periodDown = checkKey(0x002E);
                bool minusDown  = checkKey(0x002D);
                io.AddKeyEvent(ImGuiKey_Period, periodDown);
                io.AddKeyEvent(ImGuiKey_Minus, minusDown);
                static bool prevKeys[12] = {};
                for (int i = 0; i <= 9; i++) {
                    bool down = checkKey(0x0030 + i) || checkKey(0xFFB0 + i);
                    io.AddKeyEvent(static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_0) + i), down);
                    if (down && !prevKeys[i]) io.AddInputCharacter(static_cast<unsigned int>('0' + i));
                    prevKeys[i] = down;
                }
                if (periodDown && !prevKeys[10]) io.AddInputCharacter('.');
                prevKeys[10] = periodDown;
                if (minusDown && !prevKeys[11]) io.AddInputCharacter('-');
                prevKeys[11] = minusDown;

                // PageUp / Shift+Up scrolls up, PageDown / Shift+Down scrolls down
                static bool prevPageUp = false, prevPageDown = false;
                static bool prevShiftUp = false, prevShiftDown = false;

                bool pageUp    = checkKey(0xFF55);
                bool pageDown  = checkKey(0xFF56);
                bool shiftUp   = checkKey(0xFFE1) && checkKey(0xFF52); // Shift + Up
                bool shiftDown = checkKey(0xFFE1) && checkKey(0xFF54); // Shift + Down

                if (pageUp && !prevPageUp) io.MouseWheel += 3.0f;
                if (pageDown && !prevPageDown) io.MouseWheel -= 3.0f;
                if (shiftUp && !prevShiftUp) io.MouseWheel += 1.0f;
                if (shiftDown && !prevShiftDown) io.MouseWheel -= 1.0f;

                prevPageUp    = pageUp;
                prevPageDown  = pageDown;
                prevShiftUp   = shiftUp;
                prevShiftDown = shiftDown;
            }
        }
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
        if (m_scaleProvisional) {
            const float live = getWaylandPointerScale(static_cast<float>(width));
            if (live > 0.0f) {
                m_scaleProvisional      = false;
                s_cachedAutoProvisional = false;
                if (std::abs(live - s_cachedAutoScale) > 0.01f) {
                    Logger::debug(
                        "Auto UI scale corrected from " + std::to_string(s_cachedAutoScale) + " to "
                        + std::to_string(live));
                    s_cachedAutoScale       = live;
                    g_triggerOverlayRescale = true;
                }
            }
        }

        if (waylandPointer) {
            // Surface coordinates are logical units; map them to swapchain pixels with the live output sizes rather
            // than the scale guessed at init, unless the user set Cursor Area Scale explicitly.
            float pointerScale = m_cursorScale;
            if (!m_cursorScaleExplicit) {
                const float live = getWaylandPointerScale(static_cast<float>(width));
                if (live > 0.0f) pointerScale = live;
            }
            updateWaylandImGuiIO(pointerScale);
            return;
        }
#endif

        // X11/XWayland coordinates are already in the swapchains pixel space. Don't multiply by UI scale here thats only needed for native Wayland.
        updateX11ImGuiIO(m_isOpen, 1.0f);
    }
} // namespace vkBasalt
