#include "keyboard_input_x11.hpp"

#include <cstdlib>
#include <cstdint>
#include <cstring>

#include <X11/X.h>
#include <imgui.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XInput2.h>
#include <xcb/xcb.h>
#include <dlfcn.h>

// Undefine X11 macros that collide with identifiers in the rest of the codebase (e.g. logger.hpp has an enum member called None, which X11/X.h #defines as 0L)
#undef None

#include "keyboard_input.hpp"
#include "logger.hpp"

#ifndef VKBASALT_WAYLAND
#define VKBASALT_WAYLAND 1
#endif
#if VKBASALT_WAYLAND
#include "keyboard_input_wayland.hpp"
#endif

namespace vkBasalt
{
    static Display* g_gameDisplay     = nullptr;
    static Window g_gameWindow        = 0;
    static Display* g_targetDisplay   = nullptr;
    static Window g_targetWindow      = 0;
    static Display* g_fallbackDisplay = nullptr; // Cached for Wayland games in Gamescope
    static Display* g_keymapDisplay   = nullptr; // Display the keymap snapshot and its pending request belong to

    // XInput2 dynamic loading for scroll wheel polling
    using PFN_XIQueryVersion = Status (*)(Display*, int*, int*);
    using PFN_XISelectEvents = int (*)(Display*, Window, XIEventMask*, int);

    static void* s_libXi                       = nullptr;
    static PFN_XIQueryVersion s_XIQueryVersion = nullptr;
    static PFN_XISelectEvents s_XISelectEvents = nullptr;

    static Display* g_scrollDisplay = nullptr;
    static int xi2_opcode           = 0;

    static bool initX11Scroll()
    {
        if (g_scrollDisplay) return true;
        if (s_libXi == nullptr) {
            s_libXi = dlopen("libXi.so.6", RTLD_LAZY | RTLD_NOLOAD);
            if (!s_libXi) s_libXi = dlopen("libXi.so.6", RTLD_LAZY);
            if (!s_libXi) {
                s_libXi = (void*) -1; // Mark as failed to avoid retrying
                return false;
            }
            s_XIQueryVersion = reinterpret_cast<PFN_XIQueryVersion>(dlsym(s_libXi, "XIQueryVersion"));
            s_XISelectEvents = reinterpret_cast<PFN_XISelectEvents>(dlsym(s_libXi, "XISelectEvents"));
        }
        if (s_libXi == (void*) -1 || !s_XIQueryVersion || !s_XISelectEvents) return false;

        const char* disVar = getenv("DISPLAY");
        if (!disVar) return false;

        // Open a dedicated connection so our event queue is completely separate from the game's
        g_scrollDisplay = XOpenDisplay(disVar);
        if (!g_scrollDisplay) return false;

        int event = 0, error = 0;
        if (!XQueryExtension(g_scrollDisplay, "XInputExtension", &xi2_opcode, &event, &error)) {
            XCloseDisplay(g_scrollDisplay);
            g_scrollDisplay = nullptr;
            return false;
        }

        int major = 2, minor = 0;
        if (s_XIQueryVersion(g_scrollDisplay, &major, &minor) == BadRequest) {
            XCloseDisplay(g_scrollDisplay);
            g_scrollDisplay = nullptr;
            return false;
        }

        Window root                                           = DefaultRootWindow(g_scrollDisplay);
        unsigned char mask_bits[XIMaskLen(XI_RawButtonPress)] = {0};
        XISetMask(mask_bits, XI_RawButtonPress);

        XIEventMask evmask;
        evmask.deviceid = XIAllMasterDevices;
        evmask.mask_len = sizeof(mask_bits);
        evmask.mask     = mask_bits;

        s_XISelectEvents(g_scrollDisplay, root, &evmask, 1);
        XFlush(g_scrollDisplay);
        Logger::debug("X11 Scroll: XInput2 RawButtonPress initialized on dedicated connection.");
        return true;
    }

    void initX11Input(void* display_ptr, void* window_ptr)
    {
        g_gameDisplay = static_cast<Display*>(display_ptr);
        g_gameWindow  = static_cast<Window>((uintptr_t) window_ptr);
        // A new connection can reuse the address of a closed one, so the keymap request must not carry over
        g_keymapDisplay = nullptr;
        Logger::debug("X11 Input: Piggybacked on game's Display and Window successfully.");
    }

    void setX11InputTarget(void* display_ptr, void* window_ptr)
    {
        g_targetDisplay = static_cast<Display*>(display_ptr);
        g_targetWindow  = static_cast<Window>((uintptr_t) window_ptr);
    }

    bool isX11PointerAvailable()
    {
        return g_targetDisplay || g_gameDisplay || g_fallbackDisplay || getenv("DISPLAY");
    }

    // Games that create their surface through XCB (GLFW prefers VK_KHR_xcb_surface) never reach our
    // Xlib hook, so we have no window handle. Recover one from the input focus and walk up to the
    // top level, otherwise coordinates would be relative to an inner client area instead of the
    // whole game window. Returns 0 when focus is None/PointerRoot.
    static Window resolveTopLevelWindow(Display* dpy)
    {
        Window focus = 0;
        int revert   = 0;
        XGetInputFocus(dpy, &focus, &revert);
        if (focus == 0 || focus == PointerRoot) return 0;

        const Window rootWin = DefaultRootWindow(dpy);
        for (int depth = 0; depth < 8 && focus != rootWin; depth++) {
            Window rootRet = 0, parent = 0, *children = nullptr;
            unsigned int childCount = 0;
            if (!XQueryTree(dpy, focus, &rootRet, &parent, &children, &childCount)) break;
            if (children) XFree(children);
            if (parent == 0 || parent == rootWin) break;
            focus = parent;
        }
        return focus;
    }

    uint32_t convertToKeySymX11(const std::string& key)
    {
        return static_cast<uint32_t>(XStringToKeysym(key.c_str()));
    }

    // The keymap query is sent in one frame and its reply collected in a later one, so the present thread never waits for
    // the X server. The functions are loaded at runtime to avoid a build dependency on libX11-xcb.
    using PFN_XGetXCBConnection  = xcb_connection_t* (*)(Display*);
    using PFN_xcb_query_keymap   = xcb_query_keymap_cookie_t (*)(xcb_connection_t*);
    using PFN_xcb_flush          = int (*)(xcb_connection_t*);
    using PFN_xcb_poll_for_reply = int (*)(xcb_connection_t*, unsigned int, void**, xcb_generic_error_t**);

    struct XcbKeymapFunctions
    {
        PFN_XGetXCBConnection getConnection = nullptr;
        PFN_xcb_query_keymap queryKeymap    = nullptr;
        PFN_xcb_flush flush                 = nullptr;
        PFN_xcb_poll_for_reply pollForReply = nullptr;

        XcbKeymapFunctions()
        {
            void* x11Xcb = dlopen("libX11-xcb.so.1", RTLD_LAZY);
            void* xcb    = dlopen("libxcb.so.1", RTLD_LAZY);
            if (!x11Xcb || !xcb) return;
            getConnection = reinterpret_cast<PFN_XGetXCBConnection>(dlsym(x11Xcb, "XGetXCBConnection"));
            queryKeymap   = reinterpret_cast<PFN_xcb_query_keymap>(dlsym(xcb, "xcb_query_keymap"));
            flush         = reinterpret_cast<PFN_xcb_flush>(dlsym(xcb, "xcb_flush"));
            pollForReply  = reinterpret_cast<PFN_xcb_poll_for_reply>(dlsym(xcb, "xcb_poll_for_reply"));
        }

        bool available() const { return getConnection && queryKeymap && flush && pollForReply; }
    };

    static char g_keymap[32]             = {};
    static bool g_keymapPending          = false;
    static unsigned int g_keymapSequence = 0;

    void updateX11Keymap()
    {
        Display* dpy = g_gameDisplay;
        if (!dpy) {
            if (!g_fallbackDisplay) {
                const char* disVar = getenv("DISPLAY");
                if (disVar) g_fallbackDisplay = XOpenDisplay(disVar);
            }
            dpy = g_fallbackDisplay;
        }
        if (dpy != g_keymapDisplay) {
            // A reply still pending on the old display is dropped, that connection may be closed already
            g_keymapDisplay = dpy;
            g_keymapPending = false;
            std::memset(g_keymap, 0, sizeof(g_keymap));
        }
        if (!dpy) return;

        static const XcbKeymapFunctions s_xcb;
        if (!s_xcb.available()) {
            XQueryKeymap(dpy, g_keymap);
            return;
        }

        xcb_connection_t* connection = s_xcb.getConnection(dpy);
        if (g_keymapPending) {
            void* reply                = nullptr;
            xcb_generic_error_t* error = nullptr;
            // Not answered yet: keep the last snapshot, a busy server only delays the hotkeys
            if (!s_xcb.pollForReply(connection, g_keymapSequence, &reply, &error)) return;
            if (reply) std::memcpy(g_keymap, static_cast<xcb_query_keymap_reply_t*>(reply)->keys, sizeof(g_keymap));
            std::free(reply);
            std::free(error);
        }
        g_keymapSequence = s_xcb.queryKeymap(connection).sequence;
        g_keymapPending  = true;
        s_xcb.flush(connection);
    }

    bool isKeyPressedX11(uint32_t ks)
    {
        if (!g_keymapDisplay) return false;
        KeyCode kc2 = XKeysymToKeycode(g_keymapDisplay, static_cast<KeySym>(ks));
        return !!(g_keymap[kc2 >> 3] & (1 << (kc2 & 7)));
    }

    float getX11UIScale()
    {
        // Cache the scale to prevent it from resetting to def during transient display  connection failures in the swapchain rebuild window (e.g., passthrough mode).
        static float s_cachedScale = -1.0f;
        if (s_cachedScale > 0.0f) {
            return s_cachedScale;
        }

        // Xft.dpi follows KDE's "Legacy X11 apps" setting: 96 when the compositor scales X11 apps (they render at
        // logical size, so the overlay must not scale again), 120 at 125% when apps scale themselves.
        Display* dpy = g_gameDisplay;
        bool own     = false;
        if (!dpy) {
            const char* disVar = getenv("DISPLAY");
            if (disVar) dpy = XOpenDisplay(disVar);
            own = true;
        }

        float scale = 1.0f;
        if (dpy) {
            // Try XGetDefault (often fails under Wine/Proton because Xrm isn't initialized)
            char* dpi = XGetDefault(dpy, "Xft", "dpi");
            if (dpi) {
                auto d = static_cast<float>(std::atof(dpi));
                if (d > 0.0f) scale = d / 96.0f;
            }

            // Fallback: calculate DPI from physical screen dimensions
            if (scale == 1.0f) {
                int screen   = DefaultScreen(dpy);
                int heightPx = DisplayHeight(dpy, screen);
                int heightMM = DisplayHeightMM(dpy, screen);
                if (heightMM > 0) {
                    double dpiCalc = static_cast<double>(heightPx) / (static_cast<double>(heightMM) / 25.4);
                    scale          = static_cast<float>(dpiCalc / 96.0);
                    // XWayland sometimes reports bogus physical sizes. Clamp to reasonable bounds.
                    if (scale < 0.5f || scale > 5.0f) scale = 1.0f;
                }
            }
            if (own) XCloseDisplay(dpy);
        }

        s_cachedScale = scale;
        return scale;
    }

    void supplementX11MouseButtons()
    {
        if (!ImGui::GetCurrentContext()) return;
        ImGuiIO& io  = ImGui::GetIO();
        Display* dpy = g_targetDisplay ? g_targetDisplay : g_gameDisplay;
        if (!dpy) {
            if (!g_fallbackDisplay) {
                const char* disVar = getenv("DISPLAY");
                if (!disVar) return;
                g_fallbackDisplay = XOpenDisplay(disVar);
                if (!g_fallbackDisplay) return;
            }
            dpy = g_fallbackDisplay;
        }

        Window win = g_targetWindow ? g_targetWindow : g_gameWindow;
        if (win == 0) win = resolveTopLevelWindow(dpy);
        if (win == 0) win = DefaultRootWindow(dpy);

        Window root = 0, child = 0;
        int root_x = 0, root_y = 0, win_x = 0, win_y = 0;
        unsigned int mask = 0;
        if (XQueryPointer(dpy, win, &root, &child, &root_x, &root_y, &win_x, &win_y, &mask)) {
            // X11: Button2=Middle, Button3=Right. ImGui: 1=Right, 2=Middle.
            if (!io.MouseDown[1]) io.MouseDown[1] = (mask & Button3Mask) != 0;
            if (!io.MouseDown[2]) io.MouseDown[2] = (mask & Button2Mask) != 0;
        }
    }

    void updateX11ImGuiIO(bool /*overlayOpen*/, float scale)
    {
        if (!ImGui::GetCurrentContext()) return;

        // Under Proton/winewayland, prefer the Wine safe, pointer only Wayland queue if it has valid data.
        // This keeps keyboard on X11 while restoring accurate surface relative mouse coordinates.
        bool isWineEnv =
            (getenv("WINELOADER") != nullptr || getenv("WINEDLLPATH") != nullptr || getenv("WINEPREFIX") != nullptr
             || getenv("STEAM_COMPAT_DATA_PATH") != nullptr);

#if VKBASALT_WAYLAND
        if (isWineEnv && !g_targetWindow && isWaylandPointerActive()) {
            float waylandScale = getWaylandPointerScale(ImGui::GetIO().DisplaySize.x);
            if (waylandScale <= 0.0f) waylandScale = getWaylandUIScale();
            if (waylandScale < 0.5f) waylandScale = scale;
            if (updateWaylandPointerImGuiIO(waylandScale)) {
                return;
            }
        }
#endif

        ImGuiIO& io  = ImGui::GetIO();
        Display* dpy = g_targetDisplay ? g_targetDisplay : g_gameDisplay;
        Window win   = g_targetWindow ? g_targetWindow : g_gameWindow;

        if (!dpy) {
            if (!g_fallbackDisplay) {
                const char* disVar = getenv("DISPLAY");
                if (!disVar) return;
                g_fallbackDisplay = XOpenDisplay(disVar);
                if (!g_fallbackDisplay) return;
            }
            dpy = g_fallbackDisplay;
        }

        // Coordinates must end up relative to the window we render into, never to the root.
        // The X11 root spans every monitor, so a game window at x=1920 would otherwise get the
        // pointer offset by that much and the cursor would only appear in the right part of the
        // overlay. Under Wine/winewayland there is no X11 window at all, so win stays 0
        // and we deliberately keep absolute screen coordinates.
        const Window rootWin = DefaultRootWindow(dpy);
        if (win == 0 && !isWineEnv) win = resolveTopLevelWindow(dpy);

        Window root = 0, child = 0;
        int root_x = 0, root_y = 0, win_x = 0, win_y = 0;
        unsigned int mask = 0;

        bool havePointer = false;
        bool translated  = false;
        int localX = 0, localY = 0;

        if (win != 0 && win != rootWin) {
            havePointer = XQueryPointer(dpy, win, &root, &child, &root_x, &root_y, &win_x, &win_y, &mask);
            if (havePointer) {
                localX = win_x;
                localY = win_y;
            }
        }

        if (!havePointer) {
            // Root is server wide and always queryable, so fall back to it rather than leaving
            // io.MousePos at -FLT_MAX, which makes ImGui drop the cursor entirely.
            Window rootChild = 0;
            havePointer      = XQueryPointer(dpy, rootWin, &root, &rootChild, &root_x, &root_y, &win_x, &win_y, &mask);
            localX           = root_x;
            localY           = root_y;

            // Convert into the game window's space. Without this the monitor offset leaks in.
            if (havePointer && win != 0 && win != rootWin) {
                int tx = 0, ty = 0;
                Window tc = 0;
                if (XTranslateCoordinates(dpy, rootWin, win, root_x, root_y, &tx, &ty, &tc)) {
                    localX     = tx;
                    localY     = ty;
                    translated = true;
                }
            }
        }

        static uint32_t s_ptrLogCounter = 0;
        if ((s_ptrLogCounter++ % 60) == 0) {
            Logger::debug(
                "X11 pointer: win=" + std::to_string(win) + " have=" + (havePointer ? "1" : "0")
                + " translated=" + (translated ? "1" : "0") + " root=" + std::to_string(root_x) + ","
                + std::to_string(root_y) + " local=" + std::to_string(localX) + "," + std::to_string(localY));
        }

        if (havePointer) {
            io.MousePos     = ImVec2(static_cast<float>(localX) * scale, static_cast<float>(localY) * scale);
            io.MouseDown[0] = (mask & Button1Mask) != 0; // Left
            io.MouseDown[1] = (mask & Button3Mask) != 0; // Right
            io.MouseDown[2] = (mask & Button2Mask) != 0; // Middle
        }

        // Poll scroll wheel via XInput2 Raw Events on a dedicated connection.
        if (initX11Scroll()) {
            XEvent ev;
            while (XPending(g_scrollDisplay) > 0) {
                XNextEvent(g_scrollDisplay, &ev);
                if (ev.type == GenericEvent && ev.xcookie.extension == xi2_opcode) {
                    if (XGetEventData(g_scrollDisplay, &ev.xcookie)) {
                        if (ev.xcookie.evtype == XI_RawButtonPress) {
                            auto* raw = static_cast<XIRawEvent*>(ev.xcookie.data);
                            if (raw->detail == 4)
                                io.MouseWheel += 1.0f;
                            else if (raw->detail == 5)
                                io.MouseWheel -= 1.0f;
                        }
                        XFreeEventData(g_scrollDisplay, &ev.xcookie);
                    }
                }
            }
        }
    }
} // namespace vkBasalt
