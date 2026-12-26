#include "hotkey_manager.hpp"
#include "overlay_manager.hpp"
#include "effect_chain.hpp"
#include "screenshot.hpp"
#include "config.hpp"
#include "format.hpp"
#include "keyboard_input.hpp"
#include "logger.hpp"
#include "logical_swapchain.hpp"
#include <cstdint>
#include <string>
#include <vulkan/vulkan_core.h>

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
#include "keyboard_input_wayland.hpp"
#endif

#include <memory>
#include <unordered_map>

namespace vkBasalt
{
    // What the AutoHDR hotkey may do for the current swapchains. A native HDR swapchain takes precedence: the game
    // brings its own HDR, so a leftover SDR swapchain (launcher, splash) must not get the autoHdr option flipped.
    enum class AutoHdrKeyAction { None, ToggleAutoHdr, ToggleManualCalibration };

    static AutoHdrKeyAction resolveAutoHdrKeyAction(
        Config* pConfig, const std::unordered_map<VkSwapchainKHR, std::shared_ptr<LogicalSwapchain>>& swapchainMap)
    {
        AutoHdrKeyAction action = AutoHdrKeyAction::None;
        for (const auto& [sc, lsc] : swapchainMap) {
            if (!lsc || lsc->retired) continue;
            if (getColorSpaceMode(lsc->sourceFormat, lsc->sourceColorSpace) != ColorSpaceMode::SDR_SRGB) {
                const bool manual = pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough") == "manual";
                return manual ? AutoHdrKeyAction::ToggleManualCalibration : AutoHdrKeyAction::None;
            }
            if (lsc->autoHdrSupported) action = AutoHdrKeyAction::ToggleAutoHdr;
        }
        return action;
    }

    bool processHotkeysAndReloads(
        std::shared_ptr<Config>& pConfig,
        std::unordered_map<VkSwapchainKHR, std::shared_ptr<LogicalSwapchain>>& swapchainMap,
        OverlayManager& overlayManager)
    {
        static uint32_t keySymbol        = convertToKeySym(pConfig->getOption<std::string>("toggleKey", "Insert"));
        static uint32_t reloadKeySymbol  = convertToKeySym(pConfig->getOption<std::string>("reloadConfigKey", "End"));
        static uint32_t overlayKeySymbol = convertToKeySym(pConfig->getOption<std::string>("overlayToggleKey", "Home"));
        static uint32_t screenshotKeySymbol =
            convertToKeySym(pConfig->getOption<std::string>("screenshotKey", "Delete"));
        static uint32_t autoHdrKeySymbol =
            convertToKeySym(pConfig->getOption<std::string>("autoHdrToggleKey", "Pause"));
        static std::string cachedToggleKey, cachedReloadKey, cachedOverlayKey, cachedScreenshotKey, cachedAutoHdrKey;
        static bool pressed           = false;
        static bool reloadPressed     = false;
        static bool overlayPressed    = false;
        static bool autoHdrPressed    = false;
        static bool screenshotPressed = false;
        static bool skipNextPresent   = false;

        // Read enableOnLaunch from config only once upon init, so runtime toggles don't conflict with it.
        static bool initialized = false;
        if (!initialized) {
            g_effectsEnabled = pConfig->getOption<bool>("enableOnLaunch", true);
            initialized      = true;
        }

        // Helpers
        auto reloadConfig = [&]() {
            pConfig             = std::make_shared<Config>();
            keySymbol           = convertToKeySym(pConfig->getOption<std::string>("toggleKey", "Insert"));
            reloadKeySymbol     = convertToKeySym(pConfig->getOption<std::string>("reloadConfigKey", "End"));
            overlayKeySymbol    = convertToKeySym(pConfig->getOption<std::string>("overlayToggleKey", "Home"));
            screenshotKeySymbol = convertToKeySym(pConfig->getOption<std::string>("screenshotKey", "Delete"));
            autoHdrKeySymbol    = convertToKeySym(pConfig->getOption<std::string>("autoHdrToggleKey", "Pause"));

            // Sync caches to prevent the refresh block below from desync
            cachedToggleKey     = pConfig->getOption<std::string>("toggleKey", "Insert");
            cachedReloadKey     = pConfig->getOption<std::string>("reloadConfigKey", "End");
            cachedOverlayKey    = pConfig->getOption<std::string>("overlayToggleKey", "Home");
            cachedScreenshotKey = pConfig->getOption<std::string>("screenshotKey", "Delete");
            cachedAutoHdrKey    = pConfig->getOption<std::string>("autoHdrToggleKey", "Pause");

            // Consume the dirty flag since we just manually synced everything
            g_configDirty = false;
        };

        auto rebuildAll = [&]() {
            for (auto& pair : swapchainMap) {
                if (pair.second->retired) continue;
                rebuildEffectChain(pair.second->pLogicalDevice, pair.second.get(), pConfig.get(), overlayManager);
            }
        };

        // Refresh cached keysyms only when config is mutated
        if (g_configDirty.exchange(false)) {
            auto tk = pConfig->getOption<std::string>("toggleKey", "Insert");
            auto rk = pConfig->getOption<std::string>("reloadConfigKey", "End");
            auto ok = pConfig->getOption<std::string>("overlayToggleKey", "Home");
            auto sk = pConfig->getOption<std::string>("screenshotKey", "Delete");
            auto ak = pConfig->getOption<std::string>("autoHdrToggleKey", "Pause");

            if (tk != cachedToggleKey) {
                keySymbol       = convertToKeySym(tk);
                cachedToggleKey = tk;
            }
            if (rk != cachedReloadKey) {
                reloadKeySymbol = convertToKeySym(rk);
                cachedReloadKey = rk;
            }
            if (ok != cachedOverlayKey) {
                overlayKeySymbol = convertToKeySym(ok);
                cachedOverlayKey = ok;
            }
            if (sk != cachedScreenshotKey) {
                screenshotKeySymbol = convertToKeySym(sk);
                cachedScreenshotKey = sk;
            }
            if (ak != cachedAutoHdrKey) {
                autoHdrKeySymbol = convertToKeySym(ak);
                cachedAutoHdrKey = ak;
            }
        }

        updateKeyState();

        // Check if any overlay is in keybinding mode (suppress all hotkeys)
        bool anyBinding = overlayManager.anyBinding();

        if (!anyBinding && isKeyPressed(keySymbol)) {
            if (!pressed) {
                g_effectsEnabled = !g_effectsEnabled.load();
                pressed          = true;
                Logger::debug(g_effectsEnabled.load() ? "vkBasalt effects enabled" : "vkBasalt effects disabled");
            }
        } else {
            pressed = false;
        }

        if (!anyBinding && isKeyPressed(reloadKeySymbol)) {
            if (!reloadPressed) {
                reloadPressed   = true;
                skipNextPresent = true;
                Logger::debug("Reloading vkBasalt config...");
                reloadConfig();
                rebuildAll();
                overlayManager.updateAllOverlays(pConfig.get(), true);
                Logger::debug("vkBasalt config reloaded successfully!");
            }
        } else {
            reloadPressed = false;
        }

        if (!anyBinding && isKeyPressed(overlayKeySymbol)) {
            if (!overlayPressed) {
                overlayPressed = true;
                overlayManager.toggleAllOverlays();
            }
        } else {
            overlayPressed = false;
        }

        // Edge triggered like the other hotkeys: the key is polled every frame, so a held key would otherwise
        // queue a capture per frame.
        if (!anyBinding && isKeyPressed(screenshotKeySymbol)) {
            if (!screenshotPressed) {
                screenshotPressed   = true;
                g_triggerScreenshot = true;
            }
        } else {
            screenshotPressed = false;
        }

        // rebuildEffectChain already detects the autoHdr flip against autoHdrWanted and forces the
        // swapchain rebuild plus passthrough reset, so we only write the config here.
        if (!anyBinding && isKeyPressed(autoHdrKeySymbol)) {
            if (!autoHdrPressed) {
                autoHdrPressed = true;
                switch (resolveAutoHdrKeyAction(pConfig.get(), swapchainMap)) {
                    case AutoHdrKeyAction::ToggleAutoHdr: {
                        bool cur = pConfig->getOption<bool>("autoHdr", true);
                        pConfig->setOption("autoHdr", cur ? "off" : "on");
                        pConfig->savePerGame();
                        Logger::debug(std::string("AutoHDR toggled ") + (cur ? "off" : "on") + " via hotkey");
                        rebuildAll();
                        overlayManager.updateAllOverlays(pConfig.get(), false);
                        break;
                    }
                    case AutoHdrKeyAction::ToggleManualCalibration: {
                        // Both states keep the HDR output effect in the chain, so this rebuilds in place.
                        bool paused               = !g_manualCalibrationPaused.load();
                        g_manualCalibrationPaused = paused;
                        Logger::debug(
                            std::string("Native HDR manual calibration ") + (paused ? "paused" : "resumed")
                            + " via hotkey");
                        rebuildAll();
                        break;
                    }
                    case AutoHdrKeyAction::None:
                        Logger::debug(
                            "AutoHDR hotkey ignored: HDR output is not available here, or the game is native HDR "
                            "without Manual Calibration");
                        break;
                }
            }
        } else {
            autoHdrPressed = false;
        }

        // Skip present (from End key reload)
        if (skipNextPresent) {
            skipNextPresent = false;
            Logger::debug("Skipping present frame to allow layout stabilization...");
            return true;
        }

        // Preview reload (in-memory config, no disk read)
        if (g_triggerPreviewReload.exchange(false)) {
            Logger::debug("Live preview rebuild (in-memory config)...");
            rebuildAll();
            Logger::debug("Preview rebuild complete.");
            return true;
        }

        // Revert reload (disk read, keep overlay open)
        if (g_triggerRevertReload.exchange(false)) {
            Logger::debug("Revert: reloading config from disk...");
            reloadConfig();
            rebuildAll();
            overlayManager.updateAllOverlays(pConfig.get(), false);
            Logger::debug("Revert complete. Config restored from disk.");
            return true;
        }

        // Soft reload (disk read, keep overlay open)
        if (g_triggerSoftReload.exchange(false)) {
            Logger::debug("ImGui requested soft reload (params only)...");
            reloadConfig();
            rebuildAll();
            overlayManager.updateAllOverlays(pConfig.get(), false);
            Logger::debug("ImGui soft reload complete. Overlay remains open.");
            return true;
        }

        // Auto UI scale learned the real display scale after the overlay was created (Wine safe Wayland mode gets
        // the output sizes a few frames late): rebuild only the overlays. Their render resources may still be in
        // use by the last overlay submission, so wait for the queue once.
        if (g_triggerOverlayRescale.exchange(false)) {
            for (auto& [sc, lsc] : swapchainMap) {
                if (lsc && lsc->pLogicalDevice) {
                    lsc->pLogicalDevice->vkd.QueueWaitIdle(lsc->pLogicalDevice->queue);
                    break;
                }
            }
            overlayManager.updateAllOverlays(pConfig.get(), true);
            Logger::debug("Overlay rebuilt for the detected display scale.");
        }

        // Hot reload (disk read, close overlay, full reinit)
        if (g_triggerHotReload.exchange(false)) {
            Logger::debug("ImGui requested hot reload via UI...");
            reloadConfig();
            overlayManager.closeAllOverlays();
            rebuildAll();
            overlayManager.updateAllOverlays(pConfig.get(), true);
            Logger::debug("ImGui hot reload complete.");
            return true;
        }

        return false; // No skip necessary, continue rendering normally
    }

} // namespace vkBasalt
