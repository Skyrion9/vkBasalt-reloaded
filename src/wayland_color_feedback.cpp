#include "wayland_color_feedback.hpp"

#ifdef VKB_HAS_COLOR_MANAGEMENT

#include <unistd.h>
#include <wayland-client.h>

#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "color-management-v1-client-protocol.h"
#include "logger.hpp"

namespace vkBasalt
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        // One per wl_display. It has its own event queue, so its events never mix with those of the game or the driver.
        struct Connection
        {
            wl_display* display          = nullptr;
            wl_event_queue* queue        = nullptr;
            wl_registry* registry        = nullptr;
            wp_color_manager_v1* manager = nullptr;
            bool ready                   = false; // the manager has listed its features
            bool parametric              = false;
        };

        struct Watch
        {
            Connection* connection                          = nullptr;
            wl_surface* surface                             = nullptr;
            wp_color_management_surface_feedback_v1* source = nullptr;
            wp_image_description_v1* description            = nullptr;
            wp_image_description_info_v1* info              = nullptr;
            bool outdated                                   = false; // changed again while a request was running
            SurfaceLuminance incoming;
            std::optional<SurfaceLuminance> current;
        };

        std::mutex g_mutex;
        // Leaked on purpose like the input state: the game may close its display before static destructors run.
        auto& g_connections = *new std::map<wl_display*, std::unique_ptr<Connection>>();
        auto& g_watches     = *new std::map<uint64_t, std::unique_ptr<Watch>>();

        bool g_changePending = false;
        bool g_hadAnswer     = false;
        Clock::time_point g_lastChange;

        constexpr auto kSettleTime = std::chrono::milliseconds(500);

        void requestDescription(Watch* watch);

        void dropRequest(Watch* watch)
        {
            if (watch->info) wp_image_description_info_v1_destroy(watch->info);
            if (watch->description) wp_image_description_v1_destroy(watch->description);
            watch->info        = nullptr;
            watch->description = nullptr;
        }

        // wp_image_description_info_v1: only the luminances matter here
        void infoDone(void* data, wp_image_description_info_v1*)
        {
            auto* watch = static_cast<Watch*>(data);
            dropRequest(watch);

            const SurfaceLuminance& next = watch->incoming;
            if (next.targetPeak > 0.0f && next.referenceWhite > 0.0f) {
                const bool changed = !watch->current || watch->current->targetPeak != next.targetPeak
                                     || watch->current->referenceWhite != next.referenceWhite;
                if (changed) {
                    watch->current  = next;
                    g_changePending = true;
                    g_lastChange    = Clock::now();
                    Logger::debug(
                        "Compositor reports display peak " + std::to_string(static_cast<int>(next.targetPeak))
                        + " nits, SDR white " + std::to_string(static_cast<int>(next.referenceWhite)) + " nits");
                }
            }
            if (watch->outdated) requestDescription(watch);
        }
        void infoIccFile(void*, wp_image_description_info_v1*, int32_t fd, uint32_t) { close(fd); }
        void infoPrimaries(
            void*, wp_image_description_info_v1*, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t)
        {}
        void infoNamed(void*, wp_image_description_info_v1*, uint32_t) {}
        void infoLuminances(void* data, wp_image_description_info_v1*, uint32_t, uint32_t, uint32_t reference)
        {
            static_cast<Watch*>(data)->incoming.referenceWhite = static_cast<float>(reference);
        }
        void infoTargetLuminance(void* data, wp_image_description_info_v1*, uint32_t, uint32_t maxLum)
        {
            static_cast<Watch*>(data)->incoming.targetPeak = static_cast<float>(maxLum);
        }
        const wp_image_description_info_v1_listener infoListener = {
            .done             = infoDone,
            .icc_file         = infoIccFile,
            .primaries        = infoPrimaries,
            .primaries_named  = infoNamed,
            .tf_power         = infoNamed,
            .tf_named         = infoNamed,
            .luminances       = infoLuminances,
            .target_primaries = infoPrimaries,
            .target_luminance = infoTargetLuminance,
            .target_max_cll   = infoNamed,
            .target_max_fall  = infoNamed};

        void descriptionFailed(void* data, wp_image_description_v1*, uint32_t, const char*)
        {
            // Keeps the last known values
            auto* watch = static_cast<Watch*>(data);
            dropRequest(watch);
            if (watch->outdated) requestDescription(watch);
        }
        void descriptionReady(void* data, wp_image_description_v1* description, uint32_t)
        {
            auto* watch     = static_cast<Watch*>(data);
            watch->incoming = {};
            watch->info     = wp_image_description_v1_get_information(description);
            wp_image_description_info_v1_add_listener(watch->info, &infoListener, watch);
        }
        void descriptionReady2(void* data, wp_image_description_v1* description, uint32_t, uint32_t)
        {
            descriptionReady(data, description, 0);
        }
        const wp_image_description_v1_listener descriptionListener = {
            .failed = descriptionFailed, .ready = descriptionReady, .ready2 = descriptionReady2};

        void requestDescription(Watch* watch)
        {
            if (watch->description) {
                watch->outdated = true;
                return;
            }
            watch->outdated    = false;
            watch->description = watch->connection->parametric
                                     ? wp_color_management_surface_feedback_v1_get_preferred_parametric(watch->source)
                                     : wp_color_management_surface_feedback_v1_get_preferred(watch->source);
            wp_image_description_v1_add_listener(watch->description, &descriptionListener, watch);
        }

        void preferredChanged(void* data, wp_color_management_surface_feedback_v1*, uint32_t)
        {
            requestDescription(static_cast<Watch*>(data));
        }
        void preferredChanged2(void* data, wp_color_management_surface_feedback_v1*, uint32_t, uint32_t)
        {
            requestDescription(static_cast<Watch*>(data));
        }
        const wp_color_management_surface_feedback_v1_listener feedbackListener = {
            .preferred_changed = preferredChanged, .preferred_changed2 = preferredChanged2};

        void managerNamed(void*, wp_color_manager_v1*, uint32_t) {}
        void managerFeature(void* data, wp_color_manager_v1*, uint32_t feature)
        {
            if (feature == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC) static_cast<Connection*>(data)->parametric = true;
        }
        void managerDone(void* data, wp_color_manager_v1*) { static_cast<Connection*>(data)->ready = true; }
        const wp_color_manager_v1_listener managerListener = {
            .supported_intent          = managerNamed,
            .supported_feature         = managerFeature,
            .supported_tf_named        = managerNamed,
            .supported_primaries_named = managerNamed,
            .done                      = managerDone};

        void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
        {
            auto* connection = static_cast<Connection*>(data);
            if (connection->manager || std::strcmp(interface, wp_color_manager_v1_interface.name) != 0) return;
            // Version 1 has everything needed. New objects inherit the registry's queue.
            connection->manager = static_cast<wp_color_manager_v1*>(
                wl_registry_bind(registry, name, &wp_color_manager_v1_interface, 1));
            wp_color_manager_v1_add_listener(connection->manager, &managerListener, connection);
        }
        void registryGlobalRemove(void*, wl_registry*, uint32_t) {}
        const wl_registry_listener registryListener = {
            .global = registryGlobal, .global_remove = registryGlobalRemove};

        void connect(Connection& connection)
        {
            connection.queue = wl_display_create_queue(connection.display);
            if (!connection.queue) return;
            auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(connection.display));
            if (!wrapper) return;
            wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), connection.queue);
            connection.registry = wl_display_get_registry(wrapper);
            wl_proxy_wrapper_destroy(wrapper);
            if (connection.registry) wl_registry_add_listener(connection.registry, &registryListener, &connection);
        }
    } // namespace

    void watchSurfaceLuminance(uint64_t surfaceKey, void* display, void* surface)
    {
        if (!display || !surface) return;
        std::scoped_lock lock(g_mutex);
        auto* wlDisplay  = static_cast<wl_display*>(display);
        auto& connection = g_connections[wlDisplay];
        if (!connection) {
            connection          = std::make_unique<Connection>();
            connection->display = wlDisplay;
        }
        // Only remembered here. The first poll sends the requests, the game may still be setting up its connection.
        auto watch            = std::make_unique<Watch>();
        watch->connection     = connection.get();
        watch->surface        = static_cast<wl_surface*>(surface);
        g_watches[surfaceKey] = std::move(watch);
    }

    void unwatchSurfaceLuminance(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        auto it = g_watches.find(surfaceKey);
        if (it == g_watches.end()) return;

        Connection* connection = it->second->connection;
        dropRequest(it->second.get());
        if (it->second->source) wp_color_management_surface_feedback_v1_destroy(it->second->source);
        g_watches.erase(it);

        // The game may close the display after its last surface, and a new one can get the same address
        for (const auto& [key, watch] : g_watches) {
            if (watch->connection == connection) return;
        }
        if (connection->manager) wp_color_manager_v1_destroy(connection->manager);
        if (connection->registry) wl_registry_destroy(connection->registry);
        if (connection->queue) wl_event_queue_destroy(connection->queue);
        g_connections.erase(connection->display);
    }

    bool pollSurfaceLuminance()
    {
        std::scoped_lock lock(g_mutex);
        if (g_watches.empty()) return false;

        for (auto& [display, connection] : g_connections) {
            if (!connection->queue) {
                connect(*connection);
                wl_display_flush(display);
            }
            // Never blocks: the game's or the driver's reader puts the events on this queue
            if (connection->queue && wl_display_dispatch_queue_pending(display, connection->queue) > 0) {
                wl_display_flush(display);
            }
        }
        for (auto& [key, watch] : g_watches) {
            if (watch->source || !watch->connection->ready) continue;
            watch->source = wp_color_manager_v1_get_surface_feedback(watch->connection->manager, watch->surface);
            wp_color_management_surface_feedback_v1_add_listener(watch->source, &feedbackListener, watch.get());
            requestDescription(watch.get());
            wl_display_flush(watch->connection->display);
        }

        // The very first answer replaces a fallback, so it applies at once
        if (!g_changePending || (g_hadAnswer && Clock::now() - g_lastChange < kSettleTime)) return false;
        g_changePending = false;
        g_hadAnswer     = true;
        return true;
    }

    std::optional<SurfaceLuminance> getSurfaceLuminance(uint64_t surfaceKey)
    {
        std::scoped_lock lock(g_mutex);
        auto it = g_watches.find(surfaceKey);
        return it != g_watches.end() ? it->second->current : std::nullopt;
    }
} // namespace vkBasalt

#else

namespace vkBasalt
{
    void watchSurfaceLuminance(uint64_t, void*, void*) {}
    void unwatchSurfaceLuminance(uint64_t) {}
    bool pollSurfaceLuminance() { return false; }
    std::optional<SurfaceLuminance> getSurfaceLuminance(uint64_t) { return std::nullopt; }
} // namespace vkBasalt

#endif
