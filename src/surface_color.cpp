#include "surface_color.hpp"

#include <algorithm>

namespace vkBasalt
{
    // Wine takes a surface over when a format is offered with VK_COLOR_SPACE_PASS_THROUGH_EXT. Proton-GE and Proton-CachyOS 11
    // are also satisfied with the sRGB color space for it. Without both, the game's color space reaches the driver.
    // Float formats: Windows games use them for nothing but scRGB. 10 bit is also an SDR format, so HDR10 keeps one channel
    // order and SDR the other. DXVK and vkd3d-proton blit into the swapchain and take whichever they find.
    void hideFormatsFromWine(std::vector<VkSurfaceFormatKHR>& formats)
    {
        const auto offers = [&](VkFormat format, VkColorSpaceKHR colorSpace) {
            return std::ranges::any_of(
                formats, [&](const VkSurfaceFormatKHR& f) { return f.format == format && f.colorSpace == colorSpace; });
        };
        constexpr VkFormat kFloat = VK_FORMAT_R16G16B16A16_SFLOAT;
        constexpr VkFormat kHdr10 = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        constexpr VkFormat kSdr10 = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
        // All or nothing: Wine keeps a surface it once described, so it must never get to do that
        if (!offers(kFloat, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) || !offers(kHdr10, VK_COLOR_SPACE_HDR10_ST2084_EXT)
            || !offers(kSdr10, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR))
            return;

        std::erase_if(formats, [](const VkSurfaceFormatKHR& f) {
            const bool passThrough = f.colorSpace == VK_COLOR_SPACE_PASS_THROUGH_EXT;
            const bool sdr         = f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            if (f.format == kFloat || f.format == kHdr10) return passThrough || sdr;
            if (f.format == kSdr10) return passThrough || f.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
            return false;
        });
    }
} // namespace vkBasalt

#ifdef VKB_HAS_COLOR_MANAGEMENT

#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>

#include "color-management-v1-client-protocol.h"
#include "logger.hpp"

namespace vkBasalt
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        // An image description of the compositor and what it says
        struct Description
        {
            std::shared_ptr<wp_image_description_v1> handle; // only valid on the connection it was read from
            SurfaceLuminance luminance;
            float maxNits    = 0.0f; // level of a code of 1.0
            bool gamma22     = false;
            bool bt2020      = false;
            bool blackIsZero = false;

            [[nodiscard]] bool known() const { return luminance.targetPeak > 0.0f && luminance.referenceWhite > 0.0f; }
            [[nodiscard]] bool canEncodeFor() const
            {
                return known() && gamma22 && bt2020 && blackIsZero && maxNits > 0.0f;
            }
            // BT.2020 counts by itself: with the brightness slider at its maximum an HDR display has no room above SDR white
            [[nodiscard]] bool showsHdr() const { return bt2020 || headroom() > 1.05f; }
            [[nodiscard]] float headroom() const
            {
                return luminance.targetPeak / std::max(luminance.referenceWhite, 1.0f);
            }
            [[nodiscard]] bool sameAs(const Description& o) const
            {
                return luminance.targetPeak == o.luminance.targetPeak
                       && luminance.referenceWhite == o.luminance.referenceWhite && maxNits == o.maxNits
                       && canEncodeFor() == o.canEncodeFor() && showsHdr() == o.showsHdr();
            }
        };

        // Reads one description after another into latest
        struct Reader
        {
            wp_image_description_v1* description = nullptr;
            wp_image_description_info_v1* info   = nullptr;
            Description incoming;
            Description latest;

            [[nodiscard]] bool busy() const { return description != nullptr; }
            void cancel()
            {
                if (info) wp_image_description_info_v1_destroy(info);
                if (description) wp_image_description_v1_destroy(description);
                info        = nullptr;
                description = nullptr;
            }
        };

        struct Output
        {
            wl_output* output                    = nullptr;
            wp_color_management_output_v1* color = nullptr;
            Reader reader;
        };

        // One per wl_display of the game. It has its own event queue, so its events never mix with those of the game or the
        // driver. askDisplays uses one more on a wl_display of the layer.
        struct Connection
        {
            wl_display* display          = nullptr;
            bool ownDisplay              = false;
            wl_event_queue* queue        = nullptr;
            wl_registry* registry        = nullptr;
            wp_color_manager_v1* manager = nullptr;
            bool parametric              = false;
            std::vector<std::unique_ptr<Output>> outputs;
        };

        struct Surface
        {
            Connection* connection                            = nullptr;
            wl_surface* surface                               = nullptr;
            wp_color_management_surface_feedback_v1* feedback = nullptr;
            bool layerMayDescribe                             = false;
            unsigned polls                                    = 0;
            bool outdated                                     = false; // changed again while a description was read
            bool describeWanted                               = false; // swapchain is encoded, handle not there yet
            Reader reader;
            Description current; // what the layer works with
            Clock::time_point changedAt;
        };

        std::mutex g_mutex;
        // Leaked on purpose like the input state: the game may close its display before static destructors run.
        auto& g_connections = *new std::map<wl_display*, std::unique_ptr<Connection>>();
        auto& g_surfaces    = *new std::map<uint64_t, std::unique_ptr<Surface>>();
        // Surfaces the layer describes. Several VkSurfaces can share a wl_surface.
        auto& g_described = *new std::map<wl_surface*, wp_color_management_surface_v1*>();

        constexpr auto kSettleTime = std::chrono::milliseconds(500);

        // Test only: VKBASALT_TEST_DISPLAY="PEAK,WHITE[@POLL] ..." pretends every display prefers an encoding with these levels
        // in nits, each from that poll (about one per frame) on. 0,0 is a display without HDR. Headless servers have no HDR
        // output. The protocol requests are the real ones.
        struct TestDisplay
        {
            SurfaceLuminance luminance;
            unsigned fromPoll = 0;
        };
        unsigned g_testPolls = 0;

        const std::vector<TestDisplay>& testDisplays()
        {
            static const auto& displays = *new std::vector<TestDisplay>([] {
                std::vector<TestDisplay> list;
                const char* env = std::getenv("VKBASALT_TEST_DISPLAY");
                std::istringstream entries(env ? env : "");
                for (std::string entry; entries >> entry;) {
                    TestDisplay d;
                    if (std::sscanf(
                            entry.c_str(), "%f,%f@%u", &d.luminance.targetPeak, &d.luminance.referenceWhite,
                            &d.fromPoll)
                        >= 2)
                        list.push_back(d);
                }
                return list;
            }());
            return displays;
        }

        const TestDisplay* testDisplay()
        {
            const TestDisplay* active = nullptr;
            for (const TestDisplay& d : testDisplays())
                if (d.fromPoll <= g_testPolls) active = &d;
            return active;
        }

        // --- Reading a description ---

        void infoDone(void* data, wp_image_description_info_v1*)
        {
            auto* reader = static_cast<Reader*>(data);
            if (const TestDisplay* test = testDisplay(); test && test->luminance.targetPeak > 0.0f) {
                reader->incoming.luminance = test->luminance;
                reader->incoming.maxNits   = test->luminance.targetPeak;
                reader->incoming.gamma22 = reader->incoming.bt2020 = reader->incoming.blackIsZero = true;
            }
            // Keep the description itself, it can become the one of the image
            reader->incoming.handle.reset(reader->description, wp_image_description_v1_destroy);
            reader->description = nullptr;
            reader->latest      = std::move(reader->incoming);
            reader->cancel();
        }
        void infoIccFile(void*, wp_image_description_info_v1*, int32_t fd, uint32_t)
        {
            close(fd);
        }
        void infoPrimaries(
            void* data,
            wp_image_description_info_v1*,
            int32_t rx,
            int32_t ry,
            int32_t gx,
            int32_t gy,
            int32_t bx,
            int32_t by,
            int32_t,
            int32_t)
        {
            const auto near = [](int32_t value, int32_t expected) { return std::abs(value - expected) < 3000; };
            static_cast<Reader*>(data)->incoming.bt2020 = near(rx, 708000) && near(ry, 292000) && near(gx, 170000)
                                                          && near(gy, 797000) && near(bx, 131000) && near(by, 46000);
        }
        void infoTargetPrimaries(
            void*,
            wp_image_description_info_v1*,
            int32_t,
            int32_t,
            int32_t,
            int32_t,
            int32_t,
            int32_t,
            int32_t,
            int32_t)
        {
        }
        void infoPower(void* data, wp_image_description_info_v1*, uint32_t exponent) // times 10000
        {
            if (exponent == 22000) static_cast<Reader*>(data)->incoming.gamma22 = true;
        }
        void infoTransferFunction(void* data, wp_image_description_info_v1*, uint32_t function)
        {
            if (function == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22)
                static_cast<Reader*>(data)->incoming.gamma22 = true;
        }
        void infoNamed(void*, wp_image_description_info_v1*, uint32_t) {}
        void infoLuminances(
            void* data, wp_image_description_info_v1*, uint32_t minimum, uint32_t maximum, uint32_t reference)
        {
            Description& d             = static_cast<Reader*>(data)->incoming;
            d.luminance.referenceWhite = static_cast<float>(reference);
            d.maxNits                  = static_cast<float>(maximum);
            d.blackIsZero              = minimum < 100; // in 0.0001 nits
        }
        void infoTargetLuminance(void* data, wp_image_description_info_v1*, uint32_t, uint32_t maxLum)
        {
            static_cast<Reader*>(data)->incoming.luminance.targetPeak = static_cast<float>(maxLum);
        }
        const wp_image_description_info_v1_listener infoListener = {
            .done             = infoDone,
            .icc_file         = infoIccFile,
            .primaries        = infoPrimaries,
            .primaries_named  = infoNamed,
            .tf_power         = infoPower,
            .tf_named         = infoTransferFunction,
            .luminances       = infoLuminances,
            .target_primaries = infoTargetPrimaries,
            .target_luminance = infoTargetLuminance,
            .target_max_cll   = infoNamed,
            .target_max_fall  = infoNamed};

        void descriptionFailed(void* data, wp_image_description_v1*, uint32_t, const char*)
        {
            static_cast<Reader*>(data)->cancel(); // keeps the last known values
        }
        void descriptionReady(void* data, wp_image_description_v1* description, uint32_t)
        {
            auto* reader     = static_cast<Reader*>(data);
            reader->incoming = {};
            reader->info     = wp_image_description_v1_get_information(description);
            wp_image_description_info_v1_add_listener(reader->info, &infoListener, reader);
        }
        [[maybe_unused]] void descriptionReady2(void* data, wp_image_description_v1* description, uint32_t, uint32_t)
        {
            descriptionReady(data, description, 0);
        }
        const wp_image_description_v1_listener descriptionListener = {
            .failed = descriptionFailed,
            .ready  = descriptionReady,
#ifdef WP_IMAGE_DESCRIPTION_V1_READY2_SINCE_VERSION // wayland-protocols from version 2 of the protocol on
            .ready2 = descriptionReady2,
#endif
        };

        void read(Reader& reader, wp_image_description_v1* description)
        {
            reader.description = description;
            wp_image_description_v1_add_listener(description, &descriptionListener, &reader);
        }

        // --- Connection and displays ---

        void managerNamed(void*, wp_color_manager_v1*, uint32_t) {}
        void managerFeature(void* data, wp_color_manager_v1*, uint32_t feature)
        {
            if (feature == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC) static_cast<Connection*>(data)->parametric = true;
        }
        void managerDone(void*, wp_color_manager_v1*) {}
        const wp_color_manager_v1_listener managerListener = {
            .supported_intent          = managerNamed,
            .supported_feature         = managerFeature,
            .supported_tf_named        = managerNamed,
            .supported_primaries_named = managerNamed,
            .done                      = managerDone};

        void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
        {
            auto* connection = static_cast<Connection*>(data);
            // Version 1 has everything needed. New objects inherit the registry's queue.
            if (!connection->manager && std::strcmp(interface, wp_color_manager_v1_interface.name) == 0) {
                connection->manager = static_cast<wp_color_manager_v1*>(
                    wl_registry_bind(registry, name, &wp_color_manager_v1_interface, 1));
                wp_color_manager_v1_add_listener(connection->manager, &managerListener, connection);
            } else if (connection->ownDisplay && std::strcmp(interface, wl_output_interface.name) == 0) {
                // Never on the game's connection: the compositor announces every wl_output of a client to the listeners of
                // its surfaces (wl_surface.enter), and Wine takes each one for its own and crashes.
                auto output    = std::make_unique<Output>();
                output->output = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, 1));
                connection->outputs.push_back(std::move(output));
            }
        }
        void registryGlobalRemove(void*, wl_registry*, uint32_t) {}
        const wl_registry_listener registryListener = {.global = registryGlobal, .global_remove = registryGlobalRemove};

        void outputChanged(void*, wp_color_management_output_v1*) {} // asked again for every new surface
        const wp_color_management_output_v1_listener outputListener = {.image_description_changed = outputChanged};

        bool roundtrip(Connection& connection)
        {
            return wl_display_roundtrip_queue(connection.display, connection.queue) >= 0;
        }

        void connect(Connection& connection)
        {
            connection.queue = wl_display_create_queue(connection.display);
            if (!connection.queue) return;
            auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(connection.display));
            if (!wrapper) return;
            wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), connection.queue);
            connection.registry = wl_display_get_registry(wrapper);
            wl_proxy_wrapper_destroy(wrapper);
            if (!connection.registry) return;
            wl_registry_add_listener(connection.registry, &registryListener, &connection);
            // The globals, then the features of the color manager
            if (roundtrip(connection) && connection.manager) roundtrip(connection);
        }

        void disconnect(Connection& connection)
        {
            for (auto& output : connection.outputs) {
                output->reader.cancel();
                output->reader.latest = {};
                if (output->color) wp_color_management_output_v1_destroy(output->color);
                wl_output_destroy(output->output);
            }
            if (connection.manager) wp_color_manager_v1_destroy(connection.manager);
            if (connection.registry) wl_registry_destroy(connection.registry);
            if (connection.queue) wl_event_queue_destroy(connection.queue);
        }

        // Takes what the compositor sent, without waiting. Other threads may read the same connection.
        void readEvents(Connection& connection)
        {
            wl_display_flush(connection.display);
            if (wl_display_prepare_read_queue(connection.display, connection.queue) != 0) return; // events are waiting
            pollfd socket = {.fd = wl_display_get_fd(connection.display), .events = POLLIN, .revents = 0};
            if (poll(&socket, 1, 0) > 0)
                wl_display_read_events(connection.display);
            else
                wl_display_cancel_read(connection.display);
        }

        Description bestDisplay(Connection& connection)
        {
            if (!connection.manager) return {};
            for (auto& output : connection.outputs) {
                if (!output->color) {
                    output->color = wp_color_manager_v1_get_output(connection.manager, output->output);
                    wp_color_management_output_v1_add_listener(output->color, &outputListener, nullptr);
                }
                if (!output->reader.busy())
                    read(output->reader, wp_color_management_output_v1_get_image_description(output->color));
            }
            // The descriptions, then their contents. The compositor may take longer, so a few more are allowed.
            const auto waiting = [&] {
                return std::ranges::any_of(connection.outputs, [](const auto& o) { return o->reader.busy(); });
            };
            for (int i = 0; i < 4 && waiting(); i++)
                if (!roundtrip(connection)) return {};

            Description best;
            for (const auto& output : connection.outputs) {
                const Description& d = output->reader.latest;
                if (!d.known()) continue;
                if (!best.known()
                    || std::pair(d.canEncodeFor(), d.headroom()) > std::pair(best.canEncodeFor(), best.headroom()))
                    best = d;
            }
            best.handle.reset(); // belongs to a connection that is about to close
            return best;
        }

        // The display a new surface most likely ends up on: the one with the most room above SDR white
        Description askDisplays()
        {
            Connection own;
            own.ownDisplay = true;
            own.display    = wl_display_connect(nullptr);
            if (!own.display) return {};
            connect(own);
            const Description best = bestDisplay(own);
            disconnect(own);
            wl_display_disconnect(own.display);
            return best;
        }

        // --- The display a surface is on ---

        void readPreferred(Surface& surface)
        {
            if (surface.reader.busy()) {
                surface.outdated = true;
                return;
            }
            surface.outdated = false;
            read(
                surface.reader, surface.connection->parametric
                                    ? wp_color_management_surface_feedback_v1_get_preferred_parametric(surface.feedback)
                                    : wp_color_management_surface_feedback_v1_get_preferred(surface.feedback));
        }
        void preferredChanged(void* data, wp_color_management_surface_feedback_v1*, uint32_t)
        {
            readPreferred(*static_cast<Surface*>(data));
        }
        [[maybe_unused]] void
        preferredChanged2(void* data, wp_color_management_surface_feedback_v1*, uint32_t, uint32_t)
        {
            readPreferred(*static_cast<Surface*>(data));
        }
        const wp_color_management_surface_feedback_v1_listener feedbackListener = {
            .preferred_changed = preferredChanged,
#ifdef WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_PREFERRED_CHANGED2_SINCE_VERSION
            .preferred_changed2 = preferredChanged2,
#endif
        };

        void logDescription(const char* what, const Description& d)
        {
            Logger::debug(
                std::string(what) + ": peak " + std::to_string(static_cast<int>(d.luminance.targetPeak))
                + " nits, SDR white " + std::to_string(static_cast<int>(d.luminance.referenceWhite))
                + " nits. Preferred encoding: 2.2 gamma " + (d.gamma22 ? "yes" : "no") + ", BT.2020 "
                + (d.bt2020 ? "yes" : "no") + ", brightest code " + std::to_string(static_cast<int>(d.maxNits))
                + " nits");
        }

        void undescribe(wl_surface* surface)
        {
            auto it = g_described.find(surface);
            if (it == g_described.end()) return;
            wp_color_management_surface_v1_destroy(it->second);
            g_described.erase(it);
        }

        void describe(Surface& surface)
        {
            surface.describeWanted = !surface.current.handle;
            if (surface.describeWanted) return; // pollSurfaceColors does it once the compositor answered
            auto& described = g_described[surface.surface];
            if (!described) described = wp_color_manager_v1_get_surface(surface.connection->manager, surface.surface);
            // Applies with the surface's next commit, which the driver does when it presents
            wp_color_management_surface_v1_set_image_description(
                described, surface.current.handle.get(), WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
        }

        Surface* findSurface(uint64_t surfaceKey)
        {
            auto it = g_surfaces.find(surfaceKey);
            return it != g_surfaces.end() ? it->second.get() : nullptr;
        }
    } // namespace

    void surfaceCreated(uint64_t surfaceKey, void* display, void* surface, bool layerMayDescribe)
    {
        if (!display || !surface) return;
        std::scoped_lock lock(g_mutex);
        auto* wlDisplay  = static_cast<wl_display*>(display);
        auto& connection = g_connections[wlDisplay];
        if (!connection) {
            connection          = std::make_unique<Connection>();
            connection->display = wlDisplay;
            connect(*connection);
        }
        auto entry              = std::make_unique<Surface>();
        entry->connection       = connection.get();
        entry->surface          = static_cast<wl_surface*>(surface);
        entry->layerMayDescribe = layerMayDescribe && connection->manager;
        entry->current          = askDisplays();
        if (entry->current.known()) logDescription("Best display", entry->current);
        g_surfaces[surfaceKey] = std::move(entry);
    }

    void surfaceDestroyed(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        Surface* surface = findSurface(surfaceKey);
        if (!surface) return;

        Connection* connection = surface->connection;
        wl_surface* wlSurface  = surface->surface;
        surface->reader.cancel();
        if (surface->feedback) wp_color_management_surface_feedback_v1_destroy(surface->feedback);
        g_surfaces.erase(surfaceKey);
        if (std::ranges::none_of(g_surfaces, [&](const auto& s) { return s.second->surface == wlSurface; }))
            undescribe(wlSurface);

        // The game may close the display after its last surface, and a new one can get the same address
        if (std::ranges::any_of(g_surfaces, [&](const auto& s) { return s.second->connection == connection; })) return;
        disconnect(*connection);
        g_connections.erase(connection->display);
    }

    bool pollSurfaceColors()
    {
        std::scoped_lock lock(g_mutex);
        if (g_surfaces.empty()) return false;

        if (!testDisplays().empty()) {
            const TestDisplay* before = testDisplay();
            g_testPolls++;
            if (testDisplay() != before)
                for (auto& [key, surface] : g_surfaces)
                    if (surface->feedback) readPreferred(*surface);
        }

        // Never blocks: the game's or the driver's reader puts the events on this queue
        // The exception is an image that is still shown without its description: some games never read their events.
        for (auto& [key, surface] : g_surfaces)
            if (surface->describeWanted && surface->feedback) readEvents(*surface->connection);
        for (auto& [display, connection] : g_connections)
            if (connection->queue && wl_display_dispatch_queue_pending(display, connection->queue) > 0)
                wl_display_flush(display);

        bool changed = false;
        for (auto& [key, surface] : g_surfaces) {
            if (!surface->connection->manager) continue;
            if (!surface->feedback) {
                // Before the surface is on a display the compositor answers with a default
                if (++surface->polls < 3) continue;
                surface->feedback =
                    wp_color_manager_v1_get_surface_feedback(surface->connection->manager, surface->surface);
                wp_color_management_surface_feedback_v1_add_listener(
                    surface->feedback, &feedbackListener, surface.get());
                readPreferred(*surface);
                surface->changedAt = Clock::now();
                wl_display_flush(surface->connection->display);
                continue;
            }
            if (surface->describeWanted && surface->reader.latest.canEncodeFor()) {
                // Even when the levels are slightly different: without a description the image is far too dark. The
                // comparison below still follows the change.
                surface->current.handle = surface->reader.latest.handle;
                describe(*surface);
            }
            if (surface->reader.busy()) {
                surface->changedAt = Clock::now();
                continue;
            }
            if (surface->outdated) {
                readPreferred(*surface);
                wl_display_flush(surface->connection->display);
                continue;
            }
            const Description& latest = surface->reader.latest;
            if (!latest.known() || Clock::now() - surface->changedAt < kSettleTime) continue;
            if (!latest.sameAs(surface->current)) {
                logDescription("Display of the game", latest);
                changed = true;
            }
            surface->current = latest;
        }
        return changed;
    }

    std::optional<SurfaceLuminance> getSurfaceLuminance(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        const Surface* surface = findSurface(surfaceKey);
        if (!surface || !surface->current.known()) return {};
        return surface->current.luminance;
    }

    std::optional<bool> displayShowsHdr(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        const Surface* surface = findSurface(surfaceKey);
        if (!surface || !surface->current.known()) return {};
        return surface->current.showsHdr();
    }

    bool layerMayDescribe(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        const Surface* surface = findSurface(surfaceKey);
        return surface && surface->layerMayDescribe;
    }

    std::optional<SurfaceLuminance> getDisplayEncoding(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        const Surface* surface = findSurface(surfaceKey);
        if (!surface || !surface->current.canEncodeFor()) return {};
        // Our image can use every code, so what counts is the level of the highest one
        return SurfaceLuminance{
            .targetPeak = surface->current.maxNits, .referenceWhite = surface->current.luminance.referenceWhite};
    }

    void describeSurface(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        Surface* surface = findSurface(surfaceKey);
        if (surface && surface->connection->manager && surface->current.canEncodeFor()) describe(*surface);
    }

    void undescribeSurface(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        Surface* surface = findSurface(surfaceKey);
        if (!surface) return;
        surface->describeWanted = false;
        undescribe(surface->surface);
    }
} // namespace vkBasalt

#else

namespace vkBasalt
{
    void surfaceCreated(uint64_t, void*, void*, bool) {}
    void surfaceDestroyed(uint64_t) {}
    bool pollSurfaceColors()
    {
        return false;
    }
    std::optional<SurfaceLuminance> getSurfaceLuminance(uint64_t)
    {
        return {};
    }
    std::optional<bool> displayShowsHdr(uint64_t)
    {
        return {};
    }
    bool layerMayDescribe(uint64_t)
    {
        return false;
    }
    std::optional<SurfaceLuminance> getDisplayEncoding(uint64_t)
    {
        return {};
    }
    void describeSurface(uint64_t) {}
    void undescribeSurface(uint64_t) {}
} // namespace vkBasalt

#endif
