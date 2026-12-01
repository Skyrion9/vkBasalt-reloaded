#include "keyboard_input_wayland.hpp"

#include "relative-pointer-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "fractional-scale-client-header.h"
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-util.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>
#include <sys/mman.h>
#include <unistd.h>
#include <imgui.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <set>
#include <map>
#include <vector>
#include <utility>
#include <fstream>
#include <cstdlib>
#include <cfloat>
#include <cstdint>
#include <string>
#include <mutex>

#include "keyboard_input.hpp"
#include "keyboard_input_x11.hpp"
#include "logger.hpp"

#ifdef wl_array_for_each
#undef wl_array_for_each
#endif
#define wl_array_for_each(pos, array) \
    for ((pos) = (decltype(pos)) (array)->data; \
         (array)->size != 0 && (const char*) (pos) < ((const char*) (array)->data + (array)->size); (pos)++)

namespace vkBasalt
{
    struct xkb_context* context_xkb = nullptr;

    struct wayland_display
    {
        int ref                       = 1;
        struct wl_event_queue* queue  = nullptr;
        struct wl_seat* seat          = nullptr;
        struct wl_keyboard* keyboard  = nullptr;
        struct wl_pointer* pointer    = nullptr;
        struct xkb_keymap* keymap_xkb = nullptr;
        struct xkb_state* state_xkb   = nullptr;
        // Physical mode (wl_output) and logical size (xdg_output) of every output, to map surface coordinates to
        // swapchain pixels. Bound on our own queue in both modes; nothing here touches the game's objects.
        struct output_info
        {
            struct wl_output* output   = nullptr;
            struct zxdg_output_v1* xdg = nullptr;
            int32_t physicalWidth      = 0;
            int32_t logicalWidth       = 0;
        };
        std::vector<std::unique_ptr<output_info>> outputs;
        struct zxdg_output_manager_v1* xdg_output_manager = nullptr;
        std::set<xkb_keysym_t> wl_pressed_keys;

        float mouse_x = 0.0f, mouse_y = 0.0f;
        bool mouse_down[5] = {false, false, false, false, false};
        float mouse_wheel  = 0.0f;
        bool mouse_valid   = false;

        // Covers both a real pointer lock (no absolute coords at all) and
        // CEF frontends that keep wl_pointer.enter valid but never delivers wl_pointer.motion.
        bool relative_only          = false;
        bool have_absolute_time     = false;
        bool pointer_seen           = false;
        uint32_t last_absolute_time = 0;

        std::vector<uint32_t> typed_chars;
        std::vector<std::pair<xkb_keysym_t, bool>> key_events; // (keysym, is_pressed)
        struct zwp_relative_pointer_manager_v1* relative_manager  = nullptr;
        struct zwp_relative_pointer_v1* relative_pointer          = nullptr;
        struct wp_fractional_scale_manager_v1* fractional_manager = nullptr;
        struct wp_fractional_scale_v1* fractional_scale           = nullptr;
        float fractional_scale_value                              = 0.0f; // 0 = not yet received from compositor

        ~wayland_display()
        {
            wl_pressed_keys.clear();
            if (fractional_scale) wp_fractional_scale_v1_destroy(fractional_scale);
            if (fractional_manager) wp_fractional_scale_manager_v1_destroy(fractional_manager);
            if (relative_pointer) zwp_relative_pointer_v1_destroy(relative_pointer);
            if (relative_manager) zwp_relative_pointer_manager_v1_destroy(relative_manager);
            for (auto& out : outputs) {
                if (out->xdg) zxdg_output_v1_destroy(out->xdg);
                if (out->output) wl_output_destroy(out->output);
            }
            outputs.clear();
            if (xdg_output_manager) zxdg_output_manager_v1_destroy(xdg_output_manager);
            if (keyboard) wl_keyboard_destroy(keyboard);
            if (pointer) wl_pointer_destroy(pointer);
            if (seat) wl_seat_destroy(seat);
            if (queue) wl_event_queue_destroy(queue);
            if (keymap_xkb) xkb_keymap_unref(keymap_xkb);
            if (state_xkb) xkb_state_unref(state_xkb);
        }
    };

    // Intentionally never destroyed. The loader unloads the layer at vkDestroyInstance, and by then the app may
    // already have called wl_display_disconnect: destroying the proxies from a static destructor would marshal
    // requests on a freed display and crash the app on exit. shutdownWaylandInput() still releases everything
    // while the display is alive; at unload the objects are simply left to the exiting process.
    static std::map<struct wl_display*, wayland_display>& displays = *new std::map<struct wl_display*, wayland_display>();
    static int g_outputScale      = 1; // Tracks the maximum scale across all displays
    static bool g_winePointerOnly = false;

    // Absolute motion older than this while relative motion keeps arriving means
    // the compositor is delivering relative only movement. Both streams share the compositor clock,
    // so normal desktop use is indifferent, this never trips.
    static constexpr uint32_t kAbsoluteStaleMs = 100;

    // wl_output listener for integer scale fallback
    static void wl_output_geometry(
        void*, struct wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t)
    {
    }
    static void wl_output_mode(void* data, struct wl_output*, uint32_t flags, int32_t width, int32_t, int32_t)
    {
        if (data && (flags & WL_OUTPUT_MODE_CURRENT))
            static_cast<wayland_display::output_info*>(data)->physicalWidth = width;
    }
    static void wl_output_done(void*, struct wl_output*) {}
    static void wl_output_scale(void*, struct wl_output*, int32_t factor)
    {
        if (factor > g_outputScale) g_outputScale = factor;
        Logger::debug("wl_output scale: " + std::to_string(factor) + " (max: " + std::to_string(g_outputScale) + ")");
    }
    static void wl_output_name(void*, struct wl_output*, const char*) {}
    static void wl_output_description(void*, struct wl_output*, const char*) {}
    static const struct wl_output_listener output_listener = {
        .geometry    = wl_output_geometry,
        .mode        = wl_output_mode,
        .done        = wl_output_done,
        .scale       = wl_output_scale,
        .name        = wl_output_name,
        .description = wl_output_description};

    static void xdg_output_logical_position(void*, struct zxdg_output_v1*, int32_t, int32_t) {}
    static void xdg_output_logical_size(void* data, struct zxdg_output_v1*, int32_t width, int32_t)
    {
        auto* out         = static_cast<wayland_display::output_info*>(data);
        out->logicalWidth = width;
        Logger::debug(
            "Wayland output: " + std::to_string(out->physicalWidth) + " px wide, " + std::to_string(width)
            + " logical");
    }
    static void xdg_output_done(void*, struct zxdg_output_v1*) {}
    static void xdg_output_name(void*, struct zxdg_output_v1*, const char*) {}
    static void xdg_output_description(void*, struct zxdg_output_v1*, const char*) {}
    static const struct zxdg_output_v1_listener xdg_output_listener = {
        .logical_position = xdg_output_logical_position,
        .logical_size     = xdg_output_logical_size,
        .done             = xdg_output_done,
        .name             = xdg_output_name,
        .description      = xdg_output_description};

    // Outputs and the xdg_output manager can be announced in any order.
    static void ensureXdgOutputs(wayland_display* wayland)
    {
        if (!wayland->xdg_output_manager) return;
        for (auto& out : wayland->outputs) {
            if (out->xdg) continue;
            out->xdg = zxdg_output_manager_v1_get_xdg_output(wayland->xdg_output_manager, out->output);
            zxdg_output_v1_add_listener(out->xdg, &xdg_output_listener, out.get());
        }
    }

    float getWaylandPointerScale(float swapchainWidth)
    {
        // A swapchain exactly as wide as an output (in pixels or in logical units) covers that output, so surface
        // coordinates span the output's logical width: 3840 px over 3072 logical units at 125% gives 1.25, a game
        // rendering at the logical 3072 gives 1.0. This holds whether or not the game honours the desktop scale.
        for (const auto& [display, wayland] : displays) {
            for (const auto& out : wayland.outputs) {
                if (out->logicalWidth <= 0 || out->physicalWidth <= 0) continue;
                const float w = swapchainWidth;
                if (std::abs(w - static_cast<float>(out->physicalWidth)) <= 1.0f
                    || std::abs(w - static_cast<float>(out->logicalWidth)) <= 1.0f) {
                    return w / static_cast<float>(out->logicalWidth);
                }
            }
        }
        // Windowed: the compositor's preferred scale for the surface when we have it, else assume the game renders
        // at its output's density.
        for (const auto& [display, wayland] : displays) {
            if (wayland.fractional_scale_value > 0.5f) return wayland.fractional_scale_value;
        }
        for (const auto& [display, wayland] : displays) {
            for (const auto& out : wayland.outputs) {
                if (out->logicalWidth > 0 && out->physicalWidth > 0)
                    return static_cast<float>(out->physicalWidth) / static_cast<float>(out->logicalWidth);
            }
        }
        return 0.0f;
    }

    float getWaylandUIScale()
    {
        // Compositor reported fractional scale (dynamic, always check first)
        for (const auto& [display, wayland] : displays) {
            if (wayland.fractional_scale_value > 0.5f) {
                Logger::debug("Using compositor fractional scale: " + std::to_string(wayland.fractional_scale_value));
                return wayland.fractional_scale_value;
            }
        }

        // Cache for static fallback sources (Env, KDE, wl_output integer scale). The display scale does not change during a swapchain rebuild, so we detect it once and cache it to prevent transient detection failures from resetting the scale to 1.0.
        static float s_cachedFallbackScale = -1.0f;
        if (s_cachedFallbackScale > 0.5f) {
            return s_cachedFallbackScale;
        }

        float sharedScale = getScaleFromEnvAndKDE();
        if (sharedScale > 0.0f) {
            s_cachedFallbackScale = sharedScale;
            return sharedScale;
        }

        if (g_outputScale > 1) {
            s_cachedFallbackScale = static_cast<float>(g_outputScale);
            return s_cachedFallbackScale;
        }

        s_cachedFallbackScale = 1.0f;
        return 1.0f;
    }

    bool isWaylandInputActive()
    {
        // Return true here so imgui_overlay takes the Wayland path and calls feedWaylandKeyEventsToImGui.
        // The X11 fallback path lacks proper AddInputCharacter support for letters/text input.
        return !displays.empty();
    }

    bool isWaylandPointerActive()
    {
        for (const auto& display_pair : displays) {
            const wayland_display& wayland = display_pair.second;

            // A registered display alone isn't enough when CEF/launcher surfaces can register Wayland while
            // the game mouse is X11. Require real pointer data, either live absolute coords, a confirmed
            // relative only stream, or a position we actually received at some point.
            if (wayland.mouse_valid || wayland.relative_only || wayland.pointer_seen) return true;
        }
        return false;
    }

    // Relative pointer listener provides mouse deltas during pointer lock
    static void relative_pointer_motion(
        void* data,
        struct zwp_relative_pointer_v1* /*pointer*/,
        uint32_t /*time_hi*/,
        uint32_t time_lo,
        wl_fixed_t dx,
        wl_fixed_t dy,
        wl_fixed_t dx_unaccel,
        wl_fixed_t dy_unaccel)
    {
        auto* wayland = static_cast<wayland_display*>(data);

        // Absolute coordinates stay authoritative whenever they are being refreshed. Ignoring the
        // deltas here keeps ordinary Wayland and XWayland games on the exact path they use today,
        // even though the relative pointer object is now always bound.
        if (wayland->mouse_valid && wayland->have_absolute_time) {
            const uint32_t age = time_lo - wayland->last_absolute_time; // unsigned, wrap safe
            if (age < kAbsoluteStaleMs) {
                wayland->relative_only = false;
                return;
            }
        }

        wayland->relative_only = true;

        // No absolute coords at all means a real pointer lock, which wants raw deltas. A stalled
        // absolute stream still tracks the compositor cursor, so use accelerated deltas there.
        const bool rawLocked = !wayland->mouse_valid;
        wayland->mouse_x += wl_fixed_to_double(rawLocked ? dx_unaccel : dx);
        wayland->mouse_y += wl_fixed_to_double(rawLocked ? dy_unaccel : dy);
    }

    static const struct zwp_relative_pointer_v1_listener relative_pointer_listener = {relative_pointer_motion};

    // Fractional scale listener: compositor tells us the preferred scale (x120)
    static void fractional_scale_preferred(void* data, struct wp_fractional_scale_v1*, uint32_t scale)
    {
        auto* wayland                   = static_cast<wayland_display*>(data);
        wayland->fractional_scale_value = static_cast<float>(scale) / 120.0f;
        Logger::debug("wp_fractional_scale preferred_scale: " + std::to_string(wayland->fractional_scale_value));
    }

    static const struct wp_fractional_scale_v1_listener fractional_scale_listener = {fractional_scale_preferred};

    static void seat_handle_capabilities(void* data, struct wl_seat* seat, uint32_t caps);
    static void seat_handle_name(void* data, struct wl_seat* seat, const char* name);
    static void
    wl_keyboard_keymap(void* data, struct wl_keyboard* wl_keyboard, uint32_t format, int32_t fd, uint32_t size);
    static void wl_keyboard_enter(
        void* data,
        struct wl_keyboard* wl_keyboard,
        uint32_t serial,
        struct wl_surface* surface,
        struct wl_array* keys);
    static void
    wl_keyboard_leave(void* data, struct wl_keyboard* wl_keyboard, uint32_t serial, struct wl_surface* surface);
    static void wl_keyboard_key(
        void* data, struct wl_keyboard* wl_keyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state);
    static void wl_keyboard_modifiers(
        void* data,
        struct wl_keyboard* wl_keyboard,
        uint32_t serial,
        uint32_t depressed,
        uint32_t latched,
        uint32_t locked,
        uint32_t group);
    static void wl_keyboard_repeat_info(void* data, struct wl_keyboard* wl_keyboard, int32_t rate, int32_t delay);
    static void registry_handle_global(
        void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version);
    static void registry_handle_global_remove(void* data, struct wl_registry* registry, uint32_t name);
    static ImGuiKey keysymToImGuiKey(xkb_keysym_t keysym);

    static void wl_pointer_enter(
        void* data,
        struct wl_pointer* wl_pointer,
        uint32_t serial,
        struct wl_surface* surface,
        wl_fixed_t surface_x,
        wl_fixed_t surface_y);
    static void
    wl_pointer_leave(void* data, struct wl_pointer* wl_pointer, uint32_t serial, struct wl_surface* surface);
    static void wl_pointer_motion(
        void* data, struct wl_pointer* wl_pointer, uint32_t time, wl_fixed_t surface_x, wl_fixed_t surface_y);
    static void wl_pointer_button(
        void* data, struct wl_pointer* wl_pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state);
    static void
    wl_pointer_axis(void* data, struct wl_pointer* wl_pointer, uint32_t time, uint32_t axis, wl_fixed_t value);

    static const struct wl_keyboard_listener keyboard_listener = {
        .keymap      = wl_keyboard_keymap,
        .enter       = wl_keyboard_enter,
        .leave       = wl_keyboard_leave,
        .key         = wl_keyboard_key,
        .modifiers   = wl_keyboard_modifiers,
        .repeat_info = wl_keyboard_repeat_info};

    // wl_pointer v5-v9 events we don't need
    static void wl_pointer_frame(void* data, struct wl_pointer* wl_pointer) {}
    static void wl_pointer_axis_source(void* data, struct wl_pointer* wl_pointer, uint32_t axis_source) {}
    static void wl_pointer_axis_stop(void* data, struct wl_pointer* wl_pointer, uint32_t time, uint32_t axis) {}
    static void wl_pointer_axis_discrete(void* data, struct wl_pointer* /*wl_pointer*/, uint32_t axis, int32_t discrete)
    {
        auto* wayland = static_cast<wayland_display*>(data);
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
            wayland->mouse_wheel += -static_cast<float>(discrete);
        }
    }
    static void wl_pointer_axis_value120(void* data, struct wl_pointer* /*wl_pointer*/, uint32_t axis, int32_t value120)
    {
        auto* wayland = static_cast<wayland_display*>(data);
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
            wayland->mouse_wheel += -static_cast<float>(value120) / 120.0f;
        }
    }
    static void
    wl_pointer_axis_relative_direction(void* data, struct wl_pointer* wl_pointer, uint32_t axis, uint32_t direction)
    {
    }

    static const struct wl_pointer_listener pointer_listener = {
        .enter                   = wl_pointer_enter,
        .leave                   = wl_pointer_leave,
        .motion                  = wl_pointer_motion,
        .button                  = wl_pointer_button,
        .axis                    = wl_pointer_axis,
        .frame                   = wl_pointer_frame,
        .axis_source             = wl_pointer_axis_source,
        .axis_stop               = wl_pointer_axis_stop,
        .axis_discrete           = wl_pointer_axis_discrete,
        .axis_value120           = wl_pointer_axis_value120,
        .axis_relative_direction = wl_pointer_axis_relative_direction};

    static const struct wl_seat_listener seat_listener = {
        .capabilities = seat_handle_capabilities, .name = seat_handle_name};

    static const struct wl_registry_listener registry_listener = {
        .global = registry_handle_global, .global_remove = registry_handle_global_remove};

    static void
    wl_keyboard_keymap(void* data, struct wl_keyboard* /*wl_keyboard*/, uint32_t format, int32_t fd, uint32_t size)
    {
        auto* wayland = static_cast<wayland_display*>(data);
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
            close(fd);
            return;
        }
        char* map_shm = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
        if (map_shm == MAP_FAILED) {
            close(fd);
            return;
        }
        if (!context_xkb) context_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (wayland->keymap_xkb && wayland->state_xkb) {
            xkb_keymap_unref(wayland->keymap_xkb);
            xkb_state_unref(wayland->state_xkb);
        }
        wayland->keymap_xkb =
            xkb_keymap_new_from_string(context_xkb, map_shm, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (wayland->keymap_xkb) wayland->state_xkb = xkb_state_new(wayland->keymap_xkb);
        munmap(reinterpret_cast<void*>(map_shm), size);
        close(fd);
    }

    static void wl_keyboard_enter(
        void* data,
        struct wl_keyboard* /*wl_keyboard*/,
        uint32_t /*serial*/,
        struct wl_surface* /*surface*/,
        struct wl_array* keys)
    {
        if (!data) return;
        auto* wayland = static_cast<wayland_display*>(data);

        // Fallback: If the compositor didn't send us the keymap (common when sharing the seat with winewayland.so),
        // create a default keymap so we can still translate keycodes to characters for ImGui text input.
        if (!wayland->state_xkb) {
            if (!context_xkb) context_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
            if (context_xkb) {
                wayland->keymap_xkb = xkb_keymap_new_from_names(context_xkb, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
                if (wayland->keymap_xkb) wayland->state_xkb = xkb_state_new(wayland->keymap_xkb);
            }
        }
        if (!wayland->state_xkb) return;
        uint32_t* key = nullptr;
        wl_array_for_each(key, keys)
        {
            xkb_keycode_t keycode = *key + 8;
            xkb_keysym_t keysym   = xkb_state_key_get_one_sym(wayland->state_xkb, keycode);
            wayland->wl_pressed_keys.insert(keysym);
        }
    }

    static void wl_keyboard_leave(
        void* data, struct wl_keyboard* /*wl_keyboard*/, uint32_t /*serial*/, struct wl_surface* /*surface*/)
    {
        auto* wayland = static_cast<wayland_display*>(data);
        if (wayland) {
            // Queue release events for ordered processing via feedWaylandKeyEventsToImGui instead of calling ImGui directly. This prevents dropped key releases and ensures events are processed in the correct frame.
            for (auto keysym : wayland->wl_pressed_keys) {
                wayland->key_events.emplace_back(keysym, false);
            }
            wayland->wl_pressed_keys.clear();
        }
    }

    static void wl_keyboard_key(
        void* data,
        struct wl_keyboard* /*wl_keyboard*/,
        uint32_t /*serial*/,
        uint32_t /*time*/,
        uint32_t key,
        uint32_t state)
    {
        if (!data) return;
        auto* wayland = static_cast<wayland_display*>(data);

        // Fallback: If the compositor didn't send us the keymap (common when sharing the seat with winewayland.so),
        // create a default keymap so we can still translate keycodes to characters for ImGui text input.
        if (!wayland->state_xkb) {
            if (!context_xkb) context_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
            if (context_xkb) {
                wayland->keymap_xkb = xkb_keymap_new_from_names(context_xkb, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
                if (wayland->keymap_xkb) {
                    wayland->state_xkb = xkb_state_new(wayland->keymap_xkb);
                    Logger::debug("Created default XKB keymap (compositor keymap not received)");
                }
            }
        }
        if (!wayland->state_xkb) return;
        xkb_keycode_t keycode = key + 8;
        xkb_keysym_t keysym   = xkb_state_key_get_one_sym(wayland->state_xkb, keycode);

        if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            wayland->wl_pressed_keys.insert(keysym);
            wayland->key_events.emplace_back(keysym, true);

            uint32_t codepoint = xkb_state_key_get_utf32(wayland->state_xkb, keycode);
            if (codepoint >= 32 && codepoint != 0x7F) {
                wayland->typed_chars.push_back(codepoint);
            }
        } else {
            wayland->wl_pressed_keys.erase(keysym);
            wayland->key_events.emplace_back(keysym, false);
        }
    }

    static void wl_keyboard_modifiers(
        void* data,
        struct wl_keyboard* /*wl_keyboard*/,
        uint32_t /*serial*/,
        uint32_t depressed,
        uint32_t latched,
        uint32_t locked,
        uint32_t group)
    {
        auto* wayland = static_cast<wayland_display*>(data);
        if (wayland && wayland->state_xkb)
            xkb_state_update_mask(wayland->state_xkb, depressed, latched, locked, 0, 0, group);
    }

    static void wl_keyboard_repeat_info(void* data, struct wl_keyboard* wl_keyboard, int32_t rate, int32_t delay) {}

    static void wl_pointer_enter(
        void* data,
        struct wl_pointer* /*wl_pointer*/,
        uint32_t /*serial*/,
        struct wl_surface* /*surface*/,
        wl_fixed_t surface_x,
        wl_fixed_t surface_y)
    {
        auto* wayland          = static_cast<wayland_display*>(data);
        wayland->mouse_x       = wl_fixed_to_double(surface_x);
        wayland->mouse_y       = wl_fixed_to_double(surface_y);
        wayland->mouse_valid   = true;
        wayland->pointer_seen  = true;
        wayland->relative_only = false;
    }

    static void
    wl_pointer_leave(void* data, struct wl_pointer* /*wl_pointer*/, uint32_t /*serial*/, struct wl_surface* /*surface*/)
    {
        auto* wayland        = static_cast<wayland_display*>(data);
        wayland->mouse_valid = false;
    }

    static void wl_pointer_motion(
        void* data, struct wl_pointer* /*wl_pointer*/, uint32_t time, wl_fixed_t surface_x, wl_fixed_t surface_y)
    {
        auto* wayland               = static_cast<wayland_display*>(data);
        wayland->mouse_x            = wl_fixed_to_double(surface_x);
        wayland->mouse_y            = wl_fixed_to_double(surface_y);
        wayland->mouse_valid        = true;
        wayland->pointer_seen       = true;
        wayland->last_absolute_time = time;
        wayland->have_absolute_time = true;
        wayland->relative_only      = false;
    }

    static void wl_pointer_button(
        void* data,
        struct wl_pointer* /*wl_pointer*/,
        uint32_t /*serial*/,
        uint32_t /*time*/,
        uint32_t button,
        uint32_t state)
    {
        auto* wayland    = static_cast<wayland_display*>(data);
        int imgui_button = -1;
        if (button == 272)
            imgui_button = 0;
        else if (button == 273)
            imgui_button = 1;
        else if (button == 274)
            imgui_button = 2;

        if (imgui_button >= 0 && imgui_button < 5) {
            wayland->mouse_down[imgui_button] = (state == WL_POINTER_BUTTON_STATE_PRESSED);
        }
    }

    static void
    wl_pointer_axis(void* data, struct wl_pointer* /*wl_pointer*/, uint32_t /*time*/, uint32_t axis, wl_fixed_t value)
    {
        auto* wayland = static_cast<wayland_display*>(data);
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
            wayland->mouse_wheel += -wl_fixed_to_double(value) / 10.0;
        }
    }

    static void seat_handle_capabilities(void* data, struct wl_seat* seat, uint32_t caps)
    {
        if (!data) return;
        auto* wayland = static_cast<wayland_display*>(data);
        Logger::debug("seat_handle_capabilities: caps=" + std::to_string(caps));

        // Keyboard is bound even in Wine-safe mode: feedWaylandKeyEventsToImGui() dispatches the private queue,
        // then calls io.AddInputCharacter() for typed characters (numbers, decimals, letters).
        // Without this, only ImGui navigation keys work via X11 fallback.
        // Bind keyboard even in Wine-safe mode so we receive key events for text input.
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !wayland->keyboard) {
            wayland->keyboard = wl_seat_get_keyboard(seat);
            // Route keyboard events to our custom queue, not the game's default queue
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland->keyboard), wayland->queue);
            wl_keyboard_add_listener(wayland->keyboard, &keyboard_listener, data);
            Logger::debug("Bound keyboard to custom queue");
        }

        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !wayland->pointer) {
            wayland->pointer = wl_seat_get_pointer(seat);
            // Route pointer events to our custom queue
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland->pointer), wayland->queue);
            wl_pointer_add_listener(wayland->pointer, &pointer_listener, data);
            Logger::debug("Bound pointer to custom queue");

            // Always bind. The object stays inert unless relative_pointer_motion sees deltas arriving
            // without absolute motion, so games that use absolute coordinates are unaffected.
            if (wayland->relative_manager && !wayland->relative_pointer) {
                wayland->relative_pointer =
                    zwp_relative_pointer_manager_v1_get_relative_pointer(wayland->relative_manager, wayland->pointer);
                // Route relative pointer events to our custom queue
                wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland->relative_pointer), wayland->queue);
                zwp_relative_pointer_v1_add_listener(wayland->relative_pointer, &relative_pointer_listener, data);
                Logger::debug("Bound relative_pointer to custom queue");
            }
        }
    }

    static void seat_handle_name(void* data, struct wl_seat* seat, const char* name) {}

    static void registry_handle_global(
        void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
    {
        if (!data) return;
        auto* wayland = static_cast<wayland_display*>(data);

        if (strcmp(interface, wl_seat_interface.name) == 0 && !wayland->seat) {
            uint32_t bind_version = (version < 9) ? version : 9;
            auto* seat =
                static_cast<struct wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, bind_version));
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(seat), wayland->queue);
            wayland->seat = seat;
            wl_seat_add_listener(wayland->seat, &seat_listener, data);
            Logger::debug("Bound wl_seat to custom queue");
        }
        if (strcmp(interface, zwp_relative_pointer_manager_v1_interface.name) == 0) {
            wayland->relative_manager = static_cast<struct zwp_relative_pointer_manager_v1*>(
                wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1));
            // Route manager events to our custom queue
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland->relative_manager), wayland->queue);
            Logger::debug("Bound relative_pointer_manager");
        }
        // Outputs are bound in Wine safe mode too: they are new objects on our own queue, unlike the fractional
        // scale object, which would collide with one Wine may already own for the game's surface.
        if (strcmp(interface, wl_output_interface.name) == 0) {
            auto info    = std::make_unique<wayland_display::output_info>();
            info->output = static_cast<struct wl_output*>(
                wl_registry_bind(registry, name, &wl_output_interface, version < 4 ? version : 4));
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(info->output), wayland->queue);
            wl_output_add_listener(info->output, &output_listener, info.get());
            wayland->outputs.push_back(std::move(info));
            ensureXdgOutputs(wayland);
        }
        if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0 && !wayland->xdg_output_manager) {
            wayland->xdg_output_manager = static_cast<struct zxdg_output_manager_v1*>(
                wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, version < 3 ? version : 3));
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland->xdg_output_manager), wayland->queue);
            ensureXdgOutputs(wayland);
        }
        if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0 && !g_winePointerOnly) {
            wayland->fractional_manager = static_cast<struct wp_fractional_scale_manager_v1*>(
                wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1));
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland->fractional_manager), wayland->queue);
            Logger::debug("Bound wp_fractional_scale_manager_v1");
        }
    }

    static void registry_handle_global_remove(void* data, struct wl_registry* registry, uint32_t name) {}

    static bool g_registryInitialized          = false;
    static struct wl_display* g_pendingDisplay = nullptr;
    static struct wl_surface* g_pendingSurface = nullptr;
    static std::mutex g_waylandMutex;

    void initWaylandInput(void* display_ptr, void* surface_ptr)
    {
        auto* display = static_cast<struct wl_display*>(display_ptr);
        auto* surface = static_cast<struct wl_surface*>(surface_ptr);
        if (!display || displays.find(display) != displays.end()) return;

        // Only store pointers. Don't create queue or do any Wayland operations here. The game's event loop may not be ready. Everything is deferred to ensureWaylandRegistryBound() which runs on the first QueuePresentKHR when the game is fully initialized.
        displays[display].ref   = 1;
        displays[display].queue = nullptr;
        g_pendingDisplay        = display;
        g_pendingSurface        = surface;
        g_registryInitialized   = false;

        Logger::debug("Wayland input: display registered, deferring all Wayland setup.");
    }

    void initWaylandPointerOnly(void* display_ptr, void* surface_ptr)
    {
        g_winePointerOnly = true;
        initWaylandInput(display_ptr, surface_ptr);
        Logger::debug("Wayland pointer-only input registered for Wine/Proton.");
    }

    // Called lazily on the first QueuePresentKHR to safely bind registry globals
    static struct wl_registry* g_wineSafeRegistry = nullptr;

    static bool isWineWaylandEnv()
    {
        static const bool cached =
            (std::getenv("WINELOADER") != nullptr || std::getenv("WINEDLLPATH") != nullptr
             || std::getenv("WINEPREFIX") != nullptr || std::getenv("STEAM_COMPAT_DATA_PATH") != nullptr);
        return cached;
    }

    static void ensureWineSafeWaylandRegistry()
    {
        struct wl_display* display = g_pendingDisplay;
        struct wl_surface* surface = g_pendingSurface;

        if (!display || displays.find(display) == displays.end()) return;

        auto& wayland = displays[display];

        if (!wayland.queue) {
            wayland.queue = wl_display_create_queue(display);
        }
        if (!wayland.queue) return;

        if (!g_wineSafeRegistry) {
            auto* display_wrapped = static_cast<struct wl_display*>(wl_proxy_create_wrapper(display));
            if (!display_wrapped) return;

            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(display_wrapped), wayland.queue);
            g_wineSafeRegistry = wl_display_get_registry(display_wrapped);
            wl_proxy_wrapper_destroy(display_wrapped);

            if (!g_wineSafeRegistry) return;

            wl_registry_add_listener(g_wineSafeRegistry, &registry_listener, &wayland);

            // Send the registry request without blocking and without stealing events from winewayland.
            wl_display_flush(display);

            Logger::debug("Wayland registry attached in Wine-safe non-blocking mode");
        }

        // Process only events that Wine's Wayland reader has already placed on our private queue.
        wl_display_dispatch_queue_pending(display, wayland.queue);

        // The fractional scale manager can arrive after the first pending dispatch.
        if (!g_winePointerOnly && wayland.fractional_manager && surface && !wayland.fractional_scale) {
            wayland.fractional_scale =
                wp_fractional_scale_manager_v1_get_fractional_scale(wayland.fractional_manager, surface);
            if (wayland.fractional_scale) {
                wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland.fractional_scale), wayland.queue);
                wp_fractional_scale_v1_add_listener(wayland.fractional_scale, &fractional_scale_listener, &wayland);
                wl_display_flush(display);
            }
        }
    }

    void ensureWaylandRegistryBound()
    {
        std::scoped_lock lock(g_waylandMutex);
        if (!g_pendingDisplay) return;

        if (isWineWaylandEnv()) {
            ensureWineSafeWaylandRegistry();
            return;
        }

        if (g_registryInitialized) return;
        g_registryInitialized = true;

        struct wl_display* display = g_pendingDisplay;
        auto& wayland              = displays[display];

        // Create the queue here, not in initWaylandInput, to avoid touching the display during the game's early initialization phase.
        if (!wayland.queue) {
            wayland.queue = wl_display_create_queue(display);
        }

        auto* display_wrapped = static_cast<struct wl_display*>(wl_proxy_create_wrapper(display));
        wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(display_wrapped), wayland.queue);
        struct wl_registry* registry = wl_display_get_registry(display_wrapped);
        wl_proxy_wrapper_destroy(display_wrapped);
        wl_registry_add_listener(registry, &registry_listener, &wayland);
        wl_display_roundtrip_queue(display, wayland.queue);
        wl_display_roundtrip_queue(display, wayland.queue);
        wl_registry_destroy(registry);

        // Create fractional scale object for the game's surface. The compositor will respond with a preferred_scale event.
        if (wayland.fractional_manager && g_pendingSurface && !wayland.fractional_scale) {
            wayland.fractional_scale =
                wp_fractional_scale_manager_v1_get_fractional_scale(wayland.fractional_manager, g_pendingSurface);
            wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(wayland.fractional_scale), wayland.queue);
            wp_fractional_scale_v1_add_listener(wayland.fractional_scale, &fractional_scale_listener, &wayland);
            // Roundtrip to receive the preferred_scale event immediately
            wl_display_roundtrip_queue(display, wayland.queue);
            Logger::debug("Created wp_fractional_scale_v1 for surface");
        }

        Logger::debug(
            "Wayland registry bound. Output scale: " + std::to_string(g_outputScale)
            + (wayland.fractional_scale_value > 0
                   ? " (fractional: " + std::to_string(wayland.fractional_scale_value) + ")"
                   : ""));
    }

    uint32_t convertToKeySymWayland(const std::string& key)
    {
        if (!context_xkb) context_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (!context_xkb) return 0;
        xkb_keysym_t keysym = xkb_keysym_from_name(key.c_str(), XKB_KEYSYM_NO_FLAGS);
        if (keysym != XKB_KEY_NoSymbol) return static_cast<uint32_t>(keysym);
        keysym = xkb_keysym_from_name(key.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
        if (keysym != XKB_KEY_NoSymbol) return static_cast<uint32_t>(keysym);
        return 0;
    }

    bool isKeyPressedWayland(uint32_t ks)
    {
        bool pressed = false;
        for (const auto& display : displays) {
            if (!display.second.queue) continue; // Queue not yet created so we skip
            wl_display_dispatch_queue_pending(display.first, display.second.queue);
            if (display.second.wl_pressed_keys.count(static_cast<xkb_keysym_t>(ks))) {
                pressed = true;
                break;
            }
        }
        return pressed;
    }

    static ImGuiKey keysymToImGuiKey(xkb_keysym_t keysym)
    {
        switch (keysym) {
            // Navigation & editing for ImGui keyboard nav
            case 0xFF09: return ImGuiKey_Tab;
            case 0xFF51: return ImGuiKey_LeftArrow;
            case 0xFF52: return ImGuiKey_UpArrow;
            case 0xFF53: return ImGuiKey_RightArrow;
            case 0xFF54: return ImGuiKey_DownArrow;
            case 0x0020: return ImGuiKey_Space;
            case 0xFF0D: return ImGuiKey_Enter;
            case 0xFF1B: return ImGuiKey_Escape;
            case 0xFF08: return ImGuiKey_Backspace;
            case 0xFFFF: return ImGuiKey_Delete;
            case 0x002D: return ImGuiKey_Minus;
            case 0x002F: return ImGuiKey_Slash;
            case 0xFF80: return ImGuiKey_KeypadEnter;
            case 0xFF50: return ImGuiKey_Home;
            case 0xFF57: return ImGuiKey_End;
            case 0xFF55: return ImGuiKey_PageUp;
            case 0xFF56: return ImGuiKey_PageDown;
            case 0xFF63: return ImGuiKey_Insert;
            case 0xFFE1: return ImGuiKey_LeftShift;
            case 0xFFE2: return ImGuiKey_RightShift;
            case 0xFFE3: return ImGuiKey_LeftCtrl;
            case 0xFFE4: return ImGuiKey_RightCtrl;
            case 0xFFE9: return ImGuiKey_LeftAlt;
            case 0xFFEA: return ImGuiKey_RightAlt;
            case 0xFFE5: return ImGuiKey_CapsLock;
            case 0xFF7F: return ImGuiKey_NumLock;
            case 0xFF14: return ImGuiKey_ScrollLock;
            case 0xFF61: return ImGuiKey_PrintScreen;
            case 0xFF13: return ImGuiKey_Pause;
            case 0xFF8D: return ImGuiKey_KeypadEnter;
            case 0xFFAF: return ImGuiKey_KeypadDivide;
            case 0xFFAA: return ImGuiKey_KeypadMultiply;
            case 0xFFAD: return ImGuiKey_KeypadSubtract;
            case 0xFFAB: return ImGuiKey_KeypadAdd;
            case 0xFFAE: return ImGuiKey_KeypadDecimal;
            case 0x002E: return ImGuiKey_Period;
            default:
                if (keysym >= 0x0030 && keysym <= 0x0039)
                    return static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_0) + (keysym - 0x0030));
                if (keysym >= 0xFFB0 && keysym <= 0xFFB9)
                    return static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_0) + (keysym - 0xFFB0));
                if (keysym >= 0x0061 && keysym <= 0x007A)
                    return static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_A) + (keysym - 0x0061));
                if (keysym >= 0x0041 && keysym <= 0x005A)
                    return static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_A) + (keysym - 0x0041));
                return ImGuiKey_None;
        }
    }

    void feedWaylandKeyEventsToImGui()
    {
        if (!ImGui::GetCurrentContext()) return;
        ImGuiIO& io = ImGui::GetIO();
        for (auto& display_pair : displays) {
            wayland_display& wayland = display_pair.second;
            if (!wayland.queue) continue;
            wl_display_dispatch_queue_pending(display_pair.first, wayland.queue);

            for (auto& [keysym, pressed] : wayland.key_events) {
                ImGuiKey imguiKey = keysymToImGuiKey(keysym);
                if (imguiKey != ImGuiKey_None) {
                    io.AddKeyEvent(imguiKey, pressed);
                }
            }
            wayland.key_events.clear();

            for (uint32_t c : wayland.typed_chars) {
                io.AddInputCharacter(c);
            }
            wayland.typed_chars.clear();
        }
    }

    bool wasSlashTypedWayland()
    {
        for (auto& display_pair : displays) {
            wayland_display& wayland = display_pair.second;
            if (wayland.wl_pressed_keys.count(0x002F)) return true; // '/' and 'f'
            if (wayland.wl_pressed_keys.count(0x0066)) return true;
        }
        return false;
    }

    void updateWaylandImGuiIO(float scale)
    {
        if (!ImGui::GetCurrentContext()) return;
        if (displays.empty()) return;
        ImGuiIO& io = ImGui::GetIO();

        // Dispatch every connection before reading. CEF front ends can register more than one
        // wl_display, and std::map orders by pointer address, so the first entry is not necessarily
        // the live one. Single display games keep the same behavior.
        for (auto& display_pair : displays) {
            if (display_pair.second.queue)
                wl_display_dispatch_queue_pending(display_pair.first, display_pair.second.queue);
        }

        wayland_display* live = nullptr;
        for (auto& display_pair : displays) {
            wayland_display& w = display_pair.second;
            if (w.mouse_valid || w.relative_only) {
                live = &w;
                break;
            }
        }
        wayland_display& wayland = live ? *live : displays.begin()->second;

        // Clamp only while integrating relative deltas. Absolute only paths keep last known position behavior.
        if (wayland.relative_only) {
            if (io.DisplaySize.x > 0 && io.DisplaySize.y > 0) {
                float maxX = io.DisplaySize.x / scale;
                float maxY = io.DisplaySize.y / scale;
                if (wayland.mouse_x < 0) wayland.mouse_x = 0;
                if (wayland.mouse_y < 0) wayland.mouse_y = 0;
                if (wayland.mouse_x > maxX) wayland.mouse_x = maxX;
                if (wayland.mouse_y > maxY) wayland.mouse_y = maxY;
            }
        }

        static uint32_t s_wlPtrLogCounter = 0;
        if ((s_wlPtrLogCounter++ % 60) == 0) {
            Logger::debug(
                "Wayland pointer: displays=" + std::to_string(displays.size()) + " live=" + (live ? "1" : "0")
                + " valid=" + (wayland.mouse_valid ? "1" : "0") + " relOnly=" + (wayland.relative_only ? "1" : "0")
                + " absTime=" + (wayland.have_absolute_time ? "1" : "0")
                + " rel=" + (wayland.relative_pointer ? "1" : "0") + " queue=" + (wayland.queue ? "1" : "0")
                + " pos=" + std::to_string(wayland.mouse_x) + "," + std::to_string(wayland.mouse_y)
                + " scale=" + std::to_string(scale));
        }

        io.MousePos = ImVec2(wayland.mouse_x * scale, wayland.mouse_y * scale);

        // Feed buttons unconditionally, they still fire during pointer lock.
        for (int i = 0; i < 5; i++)
            io.MouseDown[i] = wayland.mouse_down[i];

        io.MouseWheel += wayland.mouse_wheel;
        wayland.mouse_wheel = 0.0f;

        // Nested compositors may not forward all buttons via wl_pointer. Supplement with X11 state (XQueryPointer is server-wide).
        supplementX11MouseButtons();
    }

    bool updateWaylandPointerImGuiIO(float scale)
    {
        if (!ImGui::GetCurrentContext()) return false;
        if (displays.empty()) return false;
        ImGuiIO& io = ImGui::GetIO();

        for (auto& display_pair : displays) {
            wayland_display& wayland = display_pair.second;
            if (!wayland.queue) continue;

            // Non-blocking dispatch of the Wine safe private queue.
            wl_display_dispatch_queue_pending(display_pair.first, wayland.queue);

            if (!wayland.mouse_valid && !wayland.relative_only) continue;

            // Clamp only while integrating relative deltas, same as the full Wayland path.
            if (wayland.relative_only) {
                if (io.DisplaySize.x > 0 && io.DisplaySize.y > 0) {
                    float maxX = io.DisplaySize.x / scale;
                    float maxY = io.DisplaySize.y / scale;
                    if (wayland.mouse_x < 0) wayland.mouse_x = 0;
                    if (wayland.mouse_y < 0) wayland.mouse_y = 0;
                    if (wayland.mouse_x > maxX) wayland.mouse_x = maxX;
                    if (wayland.mouse_y > maxY) wayland.mouse_y = maxY;
                }
            }

            static bool s_loggedWaylandPointer = false;
            if (!s_loggedWaylandPointer) {
                Logger::debug("Wine-safe Wayland pointer active");
                s_loggedWaylandPointer = true;
            }

            io.MousePos = ImVec2(wayland.mouse_x * scale, wayland.mouse_y * scale);
            for (int i = 0; i < 5; i++)
                io.MouseDown[i] = wayland.mouse_down[i];
            io.MouseWheel += wayland.mouse_wheel;
            wayland.mouse_wheel = 0.0f;
            return true;
        }
        return false;
    }

    void clearWaylandInputQueues()
    {
        for (auto& display_pair : displays) {
            wayland_display& wayland = display_pair.second;
            wayland.key_events.clear();
            wayland.typed_chars.clear();
            for (bool& i : wayland.mouse_down)
                i = false;
            wayland.mouse_wheel = 0.0f;
        }
        if (ImGui::GetCurrentContext()) {
            ImGuiIO& io = ImGui::GetIO();
            io.ClearInputKeys();
            io.InputQueueCharacters.resize(0);
            for (bool& i : io.MouseDown)
                i = false;
            io.MouseWheel = 0.0f;
        }
    }

    float consumeWaylandMouseWheel()
    {
        float total = 0.0f;
        for (auto& display_pair : displays) {
            wayland_display& wayland = display_pair.second;
            if (!wayland.queue) continue;
            wl_display_dispatch_queue_pending(display_pair.first, wayland.queue);
            total += wayland.mouse_wheel;
            wayland.mouse_wheel = 0.0f;
        }
        return total;
    }

    void shutdownWaylandInput()
    {
        std::scoped_lock lock(g_waylandMutex);

        if (g_wineSafeRegistry) {
            wl_registry_destroy(g_wineSafeRegistry);
            g_wineSafeRegistry = nullptr;
        }

        g_registryInitialized = false;
        g_pendingDisplay      = nullptr;
        g_pendingSurface      = nullptr;
        g_winePointerOnly     = false;
        displays.clear(); // wayland_display destructors clean up all Wayland resources
        if (context_xkb) {
            xkb_context_unref(context_xkb);
            context_xkb = nullptr;
        }
        Logger::debug("Wayland input shut down.");
    }
} // namespace vkBasalt
