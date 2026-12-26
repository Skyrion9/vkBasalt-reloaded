#include "effect_chain.hpp"

#include <cmath>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <string>
#include <functional>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan_core.h>

#include "effect.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "config.hpp"
#include "overlay_manager.hpp"
#include "imgui_overlay.hpp"
#include "logger.hpp"
#include "util.hpp"
#include "command_buffer.hpp"
#include "format.hpp"
#include "effect_registry.hpp"
#include "output_stages.hpp"
#include "effect_reshade.hpp"
#include "effect_transfer.hpp"
#include "pipeline_cache.hpp"
#include "compute_pass.hpp"
#include "frame_analyzer.hpp"
#include "effect_nit_calibration.hpp"
#include "effect_hdr_debug.hpp"
#include "layer_globals.hpp"

namespace vkBasalt
{
    bool isHdrOutputNeeded(Config* pConfig, LogicalSwapchain* pLogicalSwapchain)
    {
        ColorSpaceMode srcCsm = getColorSpaceMode(pLogicalSwapchain->sourceFormat, pLogicalSwapchain->sourceColorSpace);
        if (srcCsm == ColorSpaceMode::SDR_SRGB) {
            return pLogicalSwapchain->autoHdrActive;
        } else {
            // Native HDR: "off" - no processing, "passthrough" and "manual" both require the effect in the chain. So does
            // encoding for the display, which "off" keeps because the compositor would cut the image otherwise.
            auto mode = pConfig->getOption<std::string>("hdrCalibrationMode", "passthrough");
            return mode != "off" || pLogicalSwapchain->displayEncoded;
        }
    }

    // The config parser turns "effects =" into [""], and an empty name otherwise reads as a real effect entry. Left
    // unfiltered, every consumer that sizes the fake image pool or assigns slices counts a phantom effect.
    // The pool grows to 2 slices for what is actually a passthrough chain. All call sites share this prune now.
    void pruneEmptyEffectNames(std::vector<std::string>& effectStrings)
    {
        effectStrings.erase(
            std::remove_if(effectStrings.begin(), effectStrings.end(), [](const std::string& s) { return s.empty(); }),
            effectStrings.end());
    }

    Effect* findEffect(const LogicalSwapchain& swapchain, const std::string& name)
    {
        for (const auto& effect : swapchain.effects) {
            if (effect->getName() == name) return effect.get();
            for (size_t i = 0; Effect* merged = effect->getMergedEffect(i); i++)
                if (merged->getName() == name) return merged;
        }
        return nullptr;
    }

    namespace
    {
        // One pass of the chain: a configured effect, and whether its shader also does the clarity and lut right after it
        struct ChainPass
        {
            std::string effect;
            bool appliesClarity = false;
            bool appliesLut     = false;
        };
    } // namespace

    // A lut only changes each pixel on its own, so the effect before it can do the lookup at the end of its shader, which saves
    // writing and reading a full screen image. A lut before another effect stays a pass: effects read their neighbors too, each
    // of those reads would need a lookup.
    // Clarity reads its neighbors too, but far away and for a wide blur only. With approximateMerge the effect before it runs it
    // with those reads taken from its own input, so the picture changes slightly. That never costs an exact merge: behind a
    // merged lut it stays a pass, and a lut behind it merges into the same shader.
    static std::vector<ChainPass> planPasses(Config* pConfig, const std::vector<std::string>& effectStrings)
    {
        const bool mergeLut     = pConfig->getOption<bool>("lutMerge", true);
        const bool mergeClarity = pConfig->getOption<bool>("approximateMerge", false);
        std::vector<ChainPass> passes;
        passes.reserve(effectStrings.size());
        for (const std::string& name : effectStrings) {
            if (mergeLut && name == "lut" && !passes.empty() && !passes.back().appliesLut
                && effectSupportsLutOutput(passes.back().effect)) {
                passes.back().appliesLut = true;
            } else if (
                mergeClarity && name == "clarity" && !passes.empty() && !passes.back().appliesClarity
                && !passes.back().appliesLut && effectSupportsClarityOutput(passes.back().effect)) {
                passes.back().appliesClarity = true;
            } else {
                passes.push_back({.effect = name});
            }
        }
        return passes;
    }

    static HdrPeak displayHdrPeak(Config* pConfig, const LogicalSwapchain* pLogicalSwapchain)
    {
        const auto surfaceKey = reinterpret_cast<uint64_t>(pLogicalSwapchain->surface);
        if (pLogicalSwapchain->displayEncoded) {
            const auto format    = getDisplayEncoding(surfaceKey);
            const bool untouched = !pLogicalSwapchain->autoHdrActive && HdrOutput::calibrationOff(pConfig);
            return format ? resolveDisplayEncodedPeak(pConfig, *format, !untouched) : pLogicalSwapchain->hdrPeak;
        }
        return resolveHdrPeak(pConfig, surfaceKey, pLogicalSwapchain->monitorName);
    }

    static HdrPeak currentHdrPeak(Config* pConfig, const LogicalSwapchain* pLogicalSwapchain)
    {
        // Without an answer from the compositor displayHdrPeak returns the value in use, which is limited already
        const bool inUse   = pLogicalSwapchain->displayEncoded
                             && !getDisplayEncoding(reinterpret_cast<uint64_t>(pLogicalSwapchain->surface));
        const HdrPeak peak = displayHdrPeak(pConfig, pLogicalSwapchain);
        return pLogicalSwapchain->autoHdrActive && !inUse ? autoHdrPeak(peak) : peak;
    }

    bool wantsDisplayEncoding(Config* pConfig, LogicalSwapchain* pLogicalSwapchain)
    {
        if (!pLogicalSwapchain->canEncodeForDisplay || !pConfig->getOption<bool>("hdrDisplayFormat", true))
            return false;
        const auto format = getDisplayEncoding(reinterpret_cast<uint64_t>(pLogicalSwapchain->surface));
        // Once in use it stays, or moving the brightness slider could recreate the swapchain back and forth
        return format && (pLogicalSwapchain->displayEncoded || kdeLimitCostsHighlights(*format));
    }

    static void updateHdrPeak(Config* pConfig, LogicalSwapchain* pLogicalSwapchain)
    {
        const HdrPeak peak = currentHdrPeak(pConfig, pLogicalSwapchain);
        if (peak.nits != pLogicalSwapchain->hdrPeak.nits || peak.source != pLogicalSwapchain->hdrPeak.source) {
            Logger::info(
                "HDR peak: " + std::to_string(static_cast<int>(peak.nits)) + " nits, "
                + hdrPeakSourceName(peak.source));
        }
        pLogicalSwapchain->hdrPeak = peak;
        // The chain about to be recorded encodes for exactly this description
        if (pLogicalSwapchain->displayEncoded) describeSurface(reinterpret_cast<uint64_t>(pLogicalSwapchain->surface));
    }

    bool wantsAutoHdr(Config* pConfig, VkFormat format, VkColorSpaceKHR colorSpace, VkSurfaceKHR surface)
    {
        if (getColorSpaceMode(format, colorSpace) != ColorSpaceMode::SDR_SRGB) return false;
        // PGO training needs the HDR code on every display
        if (std::getenv("VKBASALT_FORCE_HDR_PGO") != nullptr) return true;
        const auto option = pConfig->getOption<std::string>("autoHdr", "on");
        if (option != "on" && option != "true" && option != "1") return false;
        return displayShowsHdr(reinterpret_cast<uint64_t>(surface)).value_or(true);
    }

    static bool autoHdrOutdated(Config* pConfig, const LogicalSwapchain* pLogicalSwapchain)
    {
        return wantsAutoHdr(
                   pConfig, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->sourceColorSpace,
                   pLogicalSwapchain->surface)
               != pLogicalSwapchain->autoHdrWanted;
    }

    bool hdrPeakOutdated(Config* pConfig, LogicalSwapchain* pLogicalSwapchain)
    {
        if (autoHdrOutdated(pConfig, pLogicalSwapchain)) return true;
        if (wantsDisplayEncoding(pConfig, pLogicalSwapchain) != pLogicalSwapchain->displayEncoded) return true;
        if (!isHdrOutputNeeded(pConfig, pLogicalSwapchain)) return false;
        const float used = pLogicalSwapchain->hdrPeak.nits;
        return std::abs(currentHdrPeak(pConfig, pLogicalSwapchain).nits - used) > used * 0.02f;
    }

    // Backstop cap for retired compute passes. QueueWaitIdle makes eviction GPU safe. The cap bounds how many dead FrameAnalyzers
    // we keep alive for CPU side ImGui scope descriptor lifetime. Derive it from swapchain depth so it scales with FIFO-2 vs mailbox-3+ setups.
    // The floor of 4 keeps rapid toggle sequences safe when imageCount is unusually small.
    static void trimComputePassGraveyard(LogicalDevice* pLogicalDevice, LogicalSwapchain* pLogicalSwapchain)
    {
        const uint32_t graveyardCap = std::max(4u, pLogicalSwapchain->imageCount + 2);
        if (pLogicalSwapchain->computePassGraveyard.size() <= graveyardCap) return;

        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);

        const size_t excess = pLogicalSwapchain->computePassGraveyard.size() - graveyardCap;
        pLogicalSwapchain->computePassGraveyard.erase(
            pLogicalSwapchain->computePassGraveyard.begin(), pLogicalSwapchain->computePassGraveyard.begin() + excess);
    }

    static void recordNoEffectChain(
        LogicalDevice* pLogicalDevice,
        LogicalSwapchain* pLogicalSwapchain,
        Config* pConfig,
        const std::vector<std::shared_ptr<Effect>>& noEffectChain)
    {
        pLogicalSwapchain->commandBuffersNoEffect =
            allocateCommandBuffer(pLogicalDevice, pLogicalSwapchain->imageCount);
        ChainTiming* timing = resolveTiming(
            pLogicalDevice, pLogicalSwapchain->timingBypass, pConfig->getOption<bool>("effectTiming", true));
        writeCommandBuffers(
            pLogicalDevice, pLogicalSwapchain, noEffectChain, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_FORMAT_UNDEFINED,
            pLogicalSwapchain->commandBuffersNoEffect, timing);
    }

    static void
    buildDefaultNoEffectChain(LogicalDevice* pLogicalDevice, LogicalSwapchain* pLogicalSwapchain, Config* pConfig)
    {
        std::vector<std::shared_ptr<Effect>> noEffectChain;

        // Free old no effect command buffers before allocating new ones to prevent leaks
        if (!pLogicalSwapchain->commandBuffersNoEffect.empty()) {
            pLogicalDevice->vkd.FreeCommandBuffers(
                pLogicalDevice->device, pLogicalDevice->commandPool, pLogicalSwapchain->commandBuffersNoEffect.size(),
                pLogicalSwapchain->commandBuffersNoEffect.data());
            pLogicalSwapchain->commandBuffersNoEffect.clear();
        }

        if (pLogicalSwapchain->fakeImages.size() < pLogicalSwapchain->imageCount) {
            Logger::err(
                "buildDefaultNoEffectChain: fakeImages pool too small ("
                + std::to_string(pLogicalSwapchain->fakeImages.size()) + " < "
                + std::to_string(pLogicalSwapchain->imageCount) + "). Skipping.");
            return;
        }

        updateHdrPeak(pConfig, pLogicalSwapchain);
        if (isHdrOutputNeeded(pConfig, pLogicalSwapchain)) {
            // Create dedicated HDR effects for the bypassed chain that read from slice 0. The main chain's NitCalibrationEffect reads from
            // the last processed slice, but in bypass mode the game renders directly to slice 0 with no intermediate effects.
            std::vector<VkImage> slice0Images(
                pLogicalSwapchain->fakeImages.begin(),
                pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount);

            // Inject HDR Debug Pattern if active. Store persistently so the UBO survives
            // beyond this function scope (command buffers reference its descriptor sets).
            if (g_hdrDebugToolActive.load() && pLogicalSwapchain->fakeImagesHaveStorage) {
                pLogicalSwapchain->defaultHdrDebugEffect = std::make_shared<HdrDebugEffect>(
                    pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->imageExtent, slice0Images,
                    pConfig);
                noEffectChain.push_back(pLogicalSwapchain->defaultHdrDebugEffect);
            }

            pLogicalSwapchain->defaultHdrEffect = std::make_shared<NitCalibrationEffect>(
                pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->destFormat,
                pLogicalSwapchain->imageExtent, slice0Images, pLogicalSwapchain->images, pConfig,
                pLogicalSwapchain->sourceColorSpace, pLogicalSwapchain->destColorSpace,
                pLogicalSwapchain->autoHdrActive, pLogicalSwapchain->hdrPeak);
            noEffectChain.push_back(pLogicalSwapchain->defaultHdrEffect);
            Logger::debug("buildDefaultNoEffectChain: HDR output effect included in no-effect chain");
        } else {
            pLogicalSwapchain->defaultTransfer = std::shared_ptr<Effect>(new TransferEffect(
                pLogicalDevice, pLogicalSwapchain->format, pLogicalSwapchain->imageExtent,
                std::vector<VkImage>(
                    pLogicalSwapchain->fakeImages.begin(),
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount),
                pLogicalSwapchain->images, pConfig));
            pLogicalSwapchain->defaultTransfer->setChainPosition(true, true);
            noEffectChain.push_back(pLogicalSwapchain->defaultTransfer);
        }

        recordNoEffectChain(pLogicalDevice, pLogicalSwapchain, pConfig, noEffectChain);
    }

    void rebuildFallbackChain(LogicalDevice* pLogicalDevice, LogicalSwapchain* pLogicalSwapchain, Config* pConfig)
    {
        // This path keeps the existing image pool. Sizing decisions are made by rebuildEffectChain before it's called.
        // Wait for GPU to finish executing the previous frame's command buffers before freeing them. Freeing in flight command buffers
        // is undefined behavior, causes crashes when AutoHDR is toggled or the last effect is removed.
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);

        if (!pLogicalSwapchain->commandBuffersEffect.empty()) {
            pLogicalDevice->vkd.FreeCommandBuffers(
                pLogicalDevice->device, pLogicalDevice->commandPool, pLogicalSwapchain->commandBuffersEffect.size(),
                pLogicalSwapchain->commandBuffersEffect.data());
            pLogicalSwapchain->commandBuffersEffect.clear();
        }
        if (!pLogicalSwapchain->commandBuffersNoEffect.empty()) {
            pLogicalDevice->vkd.FreeCommandBuffers(
                pLogicalDevice->device, pLogicalDevice->commandPool, pLogicalSwapchain->commandBuffersNoEffect.size(),
                pLogicalSwapchain->commandBuffersNoEffect.data());
            pLogicalSwapchain->commandBuffersNoEffect.clear();
        }

        // Move compute passes to the graveyard instead of destroying them immediately. The overlay may still hold scope texture descriptor
        // sets referencing images owned by the FrameAnalyzer. Destroying them now would cause use after free.
        for (auto& pass : pLogicalSwapchain->computePasses) {
            pLogicalSwapchain->computePassGraveyard.push_back(pass);
        }
        pLogicalSwapchain->computePasses.clear();

        trimComputePassGraveyard(pLogicalDevice, pLogicalSwapchain);

        pLogicalSwapchain->effects.clear();
        pLogicalSwapchain->nitCalibrationEffect = nullptr;
        pLogicalSwapchain->defaultTransfer.reset();
        pLogicalSwapchain->defaultHdrEffect.reset();
        pLogicalSwapchain->defaultHdrDebugEffect.reset();
        buildDefaultNoEffectChain(pLogicalDevice, pLogicalSwapchain, pConfig);
    }

    // Test only: VKBASALT_TEST_FORCE_COLORSPACE=pq|hlg|scrgb hands built in effects an HDR color space on an SDR
    // swapchain, so their HDR spec constant path can be compiled, measured (test_perf.sh --hdr) and compared
    // between builds. The output is not meant to look right, only to be deterministic. Swapchain, AutoHDR and
    // screenshot handling keep using the real color space.
    static VkColorSpaceKHR effectColorSpace(VkColorSpaceKHR actual)
    {
        static const VkColorSpaceKHR forced = []() {
            const char* v = std::getenv("VKBASALT_TEST_FORCE_COLORSPACE");
            if (!v || !*v) return VK_COLOR_SPACE_MAX_ENUM_KHR;
            if (!std::strcmp(v, "pq")) return VK_COLOR_SPACE_HDR10_ST2084_EXT;
            if (!std::strcmp(v, "hlg")) return VK_COLOR_SPACE_HDR10_HLG_EXT;
            if (!std::strcmp(v, "scrgb")) return VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
            Logger::warn(std::string("VKBASALT_TEST_FORCE_COLORSPACE: unknown value '") + v + "', ignored");
            return VK_COLOR_SPACE_MAX_ENUM_KHR;
        }();
        if (forced == VK_COLOR_SPACE_MAX_ENUM_KHR) return actual;
        Logger::debug("Test override: effects use forced color space " + std::to_string(static_cast<int>(forced)));
        return forced;
    }

    bool scopesActivelyViewed()
    {
        // 60 frames of hysteresis: bridges the 1-2 frames where renderOverlay is skipped during an
        // OUT_OF_DATE rebuild, and tolerates games that take a few frames to recreate the swapchain.
        constexpr uint64_t ACTIVE_WINDOW = 60;
        uint64_t current                 = g_globalFrameCounter.load(std::memory_order_relaxed);
        uint64_t lastViewed              = g_scopesLastViewedFrame.load(std::memory_order_relaxed);
        return lastViewed != 0 && (current - lastViewed) < ACTIVE_WINDOW;
    }

    void removeUnviewedScopes(LogicalSwapchain* pLogicalSwapchain, Config* pConfig)
    {
        auto& passes          = pLogicalSwapchain->computePasses;
        const auto isAnalyzer = [](const auto& pass) { return pass->asFrameAnalyzer() != nullptr; };
        // A pending swapchain rebuild creates the chain without them anyway
        if (pLogicalSwapchain->forceSwapchainRebuild || std::ranges::none_of(passes, isAnalyzer)) return;

        LogicalDevice* pLogicalDevice = pLogicalSwapchain->pLogicalDevice;
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);

        // The overlay may still hold descriptor sets of their images
        for (const auto& pass : passes)
            if (isAnalyzer(pass)) pLogicalSwapchain->computePassGraveyard.push_back(pass);
        std::erase_if(passes, isAnalyzer);
        trimComputePassGraveyard(pLogicalDevice, pLogicalSwapchain);

        const auto freeCommandBuffers = [&](std::vector<VkCommandBuffer>& commandBuffers) {
            pLogicalDevice->vkd.FreeCommandBuffers(
                pLogicalDevice->device, pLogicalDevice->commandPool, commandBuffers.size(), commandBuffers.data());
            commandBuffers.clear();
        };
        if (!pLogicalSwapchain->commandBuffersEffect.empty()) {
            freeCommandBuffers(pLogicalSwapchain->commandBuffersEffect);
            pLogicalSwapchain->commandBuffersEffect =
                allocateCommandBuffer(pLogicalDevice, pLogicalSwapchain->imageCount);
            const bool hasDepth = !pLogicalDevice->depthImageViews.empty();
            ChainTiming* timing = resolveTiming(
                pLogicalDevice, pLogicalSwapchain->timingMain, pConfig->getOption<bool>("effectTiming", true));
            writeCommandBuffers(
                pLogicalDevice, pLogicalSwapchain, pLogicalSwapchain->effects,
                hasDepth ? pLogicalDevice->depthImages[0] : VK_NULL_HANDLE,
                hasDepth ? pLogicalDevice->depthImageViews[0] : VK_NULL_HANDLE,
                hasDepth ? pLogicalDevice->depthFormats[0] : VK_FORMAT_UNDEFINED,
                pLogicalSwapchain->commandBuffersEffect, timing);
        }
        // The chain for switched off effects measures too
        if (!pLogicalSwapchain->commandBuffersNoEffect.empty()) {
            std::vector<std::shared_ptr<Effect>> noEffectChain;
            if (pLogicalSwapchain->defaultHdrEffect) {
                if (g_hdrDebugToolActive.load() && pLogicalSwapchain->defaultHdrDebugEffect)
                    noEffectChain.push_back(pLogicalSwapchain->defaultHdrDebugEffect);
                noEffectChain.push_back(pLogicalSwapchain->defaultHdrEffect);
            } else if (pLogicalSwapchain->defaultTransfer) {
                noEffectChain.push_back(pLogicalSwapchain->defaultTransfer);
            }
            freeCommandBuffers(pLogicalSwapchain->commandBuffersNoEffect);
            recordNoEffectChain(pLogicalDevice, pLogicalSwapchain, pConfig, noEffectChain);
        }
        Logger::debug("removed compute passes (FrameAnalyzer), the scopes are not on screen");
    }

    // Whether the last normal effect may render straight into the real swapchain images, skipping the final transfer.
    // Render pass effects only need COLOR_ATTACHMENT_BIT, which every swapchain format supports.
    bool
    canWriteDirectToRealSwapchain(LogicalDevice* pLogicalDevice, VkFormat realSwapchainFormat, const std::string& name)
    {
        if (effectRequiresStorageBit(name)) return false;

        // The effect renders through its UNORM output view. CreateSwapchainKHR only adds that view format when the device supports mutable format.
        // So without it an SRGB real swapchain can't expose the view and the write is invalid. Fall back to a fake slice plus the trailing transfer.
        if (!pLogicalDevice || !pLogicalDevice->supportsMutableFormat) return false;

        (void) realSwapchainFormat;
        return true;
    }

    // Whether the last effect does the HDR output in its own shader, which saves writing and reading a full screen image: the
    // conversion under Auto HDR, or the calibration of a native HDR10 or scRGB game. The HDR debug pattern is drawn before that, so
    // it keeps the separate HDR pass.
    static bool canMergeHdrOutput(
        Config* pConfig, const LogicalSwapchain* pLogicalSwapchain, const std::vector<std::string>& effectStrings)
    {
        if (effectStrings.empty() || !effectSupportsHdrOutput(effectStrings.back())) return false;
        const ColorSpaceMode source =
            getColorSpaceMode(pLogicalSwapchain->sourceFormat, pLogicalSwapchain->sourceColorSpace);
        const ColorSpaceMode dest = getColorSpaceMode(pLogicalSwapchain->destFormat, pLogicalSwapchain->destColorSpace);
        // What effectToHdrOutput in hdr_output.h can write
        bool supported = false;
        switch (source) {
            case ColorSpaceMode::SDR_SRGB:
                supported = pLogicalSwapchain->autoHdrActive
                            && (pLogicalSwapchain->displayEncoded || dest == ColorSpaceMode::HDR10_PQ);
                break;
            case ColorSpaceMode::HDR10_PQ:
            case ColorSpaceMode::HDR_SCRGB: supported = pLogicalSwapchain->displayEncoded || dest == source; break;
            default: break;
        }
        return supported && !g_hdrDebugToolActive.load() && pConfig->getOption<bool>("hdrMergeOutput", true);
    }

    bool chainNeedsStorageImages(
        LogicalDevice* pLogicalDevice,
        const LogicalSwapchain* pLogicalSwapchain,
        const std::vector<std::string>& effectStrings)
    {
        const bool needed = g_hdrDebugToolActive.load() || std::ranges::any_of(effectStrings, effectRequiresStorageBit);
        return needed && supportsStorageImage(pLogicalDevice, convertToUNORM(pLogicalSwapchain->sourceFormat));
    }

    // Ping pong buffering: fake slices 0 and 1 strictly alternate, slice 0 being the game's initial render target.
    // One slice suffices when nothing has to be ping-ponged into a second buffer:
    // - no normal effects at all (chain is a transfer, or HDR output reads slice 0 and writes the real images)
    // - one normal effect that can direct write the real images (graphics effect with no HDR output appended)
    // - one normal effect that converts to HDR itself (reads slice 0, writes the real images)
    // - one normal effect that works in place (reads and writes slice 0; transfer/HDR then reads slice 0)
    uint32_t getRequiredFakeSlices(
        LogicalDevice* pLogicalDevice,
        Config* pConfig,
        const LogicalSwapchain* pLogicalSwapchain,
        const std::vector<std::string>& effectStrings,
        bool hdrOutputNeeded,
        bool effectsBypassed)
    {
        if (effectsBypassed || effectStrings.empty()) return 1;

        const std::vector<ChainPass> passes = planPasses(pConfig, effectStrings);
        if (passes.size() == 1) {
            const std::string& name = passes[0].effect;
            if (!hdrOutputNeeded && canWriteDirectToRealSwapchain(pLogicalDevice, pLogicalSwapchain->format, name))
                return 1;
            if (hdrOutputNeeded && canMergeHdrOutput(pConfig, pLogicalSwapchain, effectStrings)) return 1;
            if (effectSupportsInPlace(name)) return 1;
            return 2;
        }
        return 2;
    }

    void buildEffectChain(
        LogicalDevice* pLogicalDevice,
        LogicalSwapchain* pLogicalSwapchain,
        VkSwapchainKHR swapchain,
        Config* pConfig,
        OverlayManager& overlayManager)
    {
        // Wait for GPU to finish executing previous frames before resetting/freeing command buffers.
        // This prevents VUID-vkResetCommandBuffer-commandBuffer-00045 when the game recreates the swapchain without calling vkDeviceWaitIdle
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);

        auto effectStrings = pConfig->getOption<std::vector<std::string>>("effects", {});
        pruneEmptyEffectNames(effectStrings);
        updateHdrPeak(pConfig, pLogicalSwapchain);

        // Append HDR Output Effect (Auto HDR or Nit Calibration)
        auto autoHdrOpt       = pConfig->getOption<std::string>("autoHdr", "on");
        bool autoHdrEnabled   = (autoHdrOpt == "on" || autoHdrOpt == "true" || autoHdrOpt == "1");
        ColorSpaceMode srcCsm = getColorSpaceMode(pLogicalSwapchain->sourceFormat, pLogicalSwapchain->sourceColorSpace);
        bool forceHdrPgo      = (std::getenv("VKBASALT_FORCE_HDR_PGO") != nullptr);
        bool shouldAppendHdrOutput =
            (srcCsm == ColorSpaceMode::SDR_SRGB && (autoHdrEnabled || forceHdrPgo) && pLogicalSwapchain->autoHdrActive)
            || (srcCsm != ColorSpaceMode::SDR_SRGB && isHdrOutputNeeded(pConfig, pLogicalSwapchain));

        // Normal effects operate on the fake images, which are always in the source format.
        VkFormat unormFormat = convertToUNORM(pLogicalSwapchain->sourceFormat);
        VkFormat srgbFormat  = convertToSRGB(pLogicalSwapchain->sourceFormat);

        // If the game outputs scRGB (16F) or HDR10 (10-bit), convertToUNORM might mistakenly return an 8-bit UNORM format, causing GPU to clamp all >1.0 linear
        // values to 1.0 during the intermediate effect's render pass, crushing bright saturated colors (like orange) into desaturated higlights before NitCalibration can tonemap.
        if (isExtendedRangeFormat(pLogicalSwapchain->sourceFormat)) {
            unormFormat = pLogicalSwapchain->sourceFormat;
            srgbFormat  = pLogicalSwapchain->sourceFormat;
        }

        // Both chains draw it, the one without effects is recorded further down
        pLogicalSwapchain->testScene.reset();
        if (g_testScene.load() != TestSceneOff && shouldAppendHdrOutput) {
            pLogicalSwapchain->testScene = std::make_shared<TestScene>(
                pLogicalDevice, unormFormat, effectColorSpace(pLogicalSwapchain->sourceColorSpace),
                pLogicalSwapchain->imageExtent,
                std::vector<VkImage>(
                    pLogicalSwapchain->fakeImages.begin(),
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount));
        }

        // These two are written inside the effect loop below, which is skipped entirely when the chain is bypassed.
        // The per effect body never runs for an empty chain. LogicalSwapchain outlives an in place rebuild. And without this reset,
        // they carry the previous chain's values into the new one. Downstream, hdrInputImages and transferSrcSlice index
        // fakeImages as begin() + imageCount * slice. A stale finalFakeSlice of 1 against a pool that shrunk to one slice reads past the end of the vector.
        pLogicalSwapchain->lastEffectWroteToReal = false;
        pLogicalSwapchain->finalFakeSlice        = 0;

        bool bypassedAndReclaimed = !g_effectsEnabled.load() && g_vramReclaimedForCurrentBypass;

        // A pool of one slice was sized for merging. Stick to that even if the debug pattern was turned on since, the separate pass
        // would index past the pool.
        const std::vector<ChainPass> passes = planPasses(pConfig, effectStrings);
        const bool singleSlicePool =
            passes.size() == 1 && pLogicalSwapchain->fakeImages.size() < pLogicalSwapchain->imageCount * 2;
        const bool mergeHdrOutput = shouldAppendHdrOutput
                                    && (canMergeHdrOutput(pConfig, pLogicalSwapchain, effectStrings)
                                        || (singleSlicePool && !effectSupportsInPlace(passes[0].effect)));
        Effect* mergedHdrEffect   = nullptr;

        if (!bypassedAndReclaimed) {
            uint32_t currentFakeSlice = 0;
            for (uint32_t i = 0; i < passes.size(); i++) {
                const std::string& effectName = passes[i].effect;
                Logger::debug("current effectString " + effectName);
                bool isLast    = (i == passes.size() - 1);
                bool isInPlace = effectSupportsInPlace(effectName);

                // Works in the game's image, so without it the image just stays as it is
                if (isInPlace && effectRequiresStorageBit(effectName) && !pLogicalSwapchain->fakeImagesHaveStorage) {
                    Logger::err(
                        "Skipping " + effectName + ": this GPU can't write to images in the game's format "
                        + std::to_string(pLogicalSwapchain->sourceFormat) + " from a compute shader");
                    continue;
                }

                // Direct write is only safe for the last effect. A mid-chain write would clobber the presentable image before the chain finished.
                // The next effect would have to sample a real image in destFormat while the chain works in sourceFormat. It's also skipped when
                // an HDR output effect follows, since that effect reads a fake slice.
                // canWriteDirectToRealSwapchain documents why compute effects are excluded even on storage bit capable formats.
                bool canDirectWrite = false;
                if (isLast && !shouldAppendHdrOutput) {
                    canDirectWrite =
                        canWriteDirectToRealSwapchain(pLogicalDevice, pLogicalSwapchain->format, effectName);
                }

                const bool writesHdr = isLast && mergeHdrOutput;

                if (canDirectWrite) isInPlace = false; // Direct write means input (fake) != output (real)

                uint32_t srcSlice = currentFakeSlice;
                uint32_t dstSlice = isInPlace ? srcSlice : (1 - srcSlice); // Ping-pong

                std::vector<VkImage> firstImages(
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * srcSlice,
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * (srcSlice + 1));
                Logger::debug(
                    std::to_string(firstImages.size()) + " images in firstImages (slice " + std::to_string(srcSlice)
                    + ")");

                std::vector<VkImage> secondImages;
                if (canDirectWrite || writesHdr) {
                    secondImages = pLogicalSwapchain->images;
                    Logger::debug("using swapchain images as second images");
                } else {
                    secondImages = std::vector<VkImage>(
                        pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * dstSlice,
                        pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * (dstSlice + 1));
                    Logger::debug("using fake slice " + std::to_string(dstSlice) + " as second images");
                }
                Logger::debug(std::to_string(secondImages.size()) + " images in secondImages");

                OutputStages stages;
                if (passes[i].appliesClarity)
                    stages.clarity = std::make_shared<ClarityStage>(pLogicalDevice, pConfig, effectName);
                if (passes[i].appliesLut) stages.lut = std::make_shared<LutStage>(pLogicalDevice, pConfig);
                if (writesHdr) {
                    stages.hdr = std::make_shared<HdrOutput>(HdrOutput::Info{
                        .pLogicalDevice   = pLogicalDevice,
                        .pConfig          = pConfig,
                        .sourceFormat     = pLogicalSwapchain->sourceFormat,
                        .sourceColorSpace = pLogicalSwapchain->sourceColorSpace,
                        .destFormat       = pLogicalSwapchain->destFormat,
                        .imageExtent      = pLogicalSwapchain->imageExtent,
                        .inputImages      = firstImages,
                        .autoHdrActive    = pLogicalSwapchain->autoHdrActive,
                        .peak             = pLogicalSwapchain->hdrPeak});
                }

                // Dispatch via factory map
                if (auto effect = createBuiltinEffect(
                        effectName, pLogicalDevice, unormFormat, srgbFormat, pLogicalSwapchain->imageExtent,
                        firstImages, secondImages, pConfig, effectColorSpace(pLogicalSwapchain->sourceColorSpace),
                        stages)) {
                    effect->setInPlace(isInPlace);
                    pLogicalSwapchain->effects.push_back(effect);
                    if (writesHdr) mergedHdrEffect = effect.get();
                    Logger::debug(
                        "created " + effectName + " effect" + (isInPlace ? " (in-place)" : "")
                        + (passes[i].appliesClarity ? " (applies Clarity)" : "")
                        + (passes[i].appliesLut ? " (applies the LUT)" : "") + (writesHdr ? " (converts to HDR)" : ""));
                } else {
                    // ReShade fallback
                    // The effect name is a config key that holds the path of its .fx file, see ReshadeEffect::createReshadeModule
                    const std::string fxPath = pConfig->getOption<std::string>(effectName, "");
                    const bool fileExists    = !fxPath.empty() && std::ifstream(fxPath).good();

                    std::shared_ptr<Effect> reshadeEffect;
                    if (fileExists) {
                        try {
                            reshadeEffect = std::make_shared<ReshadeEffect>(
                                pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->imageExtent,
                                firstImages, secondImages, pConfig, effectName);
                            Logger::debug("created ReshadeEffect for " + effectName);
                        } catch (const std::exception& e) {
                            Logger::err("Skipping effect '" + effectName + "': " + e.what());
                        }
                    } else {
                        Logger::err("Unknown or missing effect: '" + effectName + "'. Skipping.");
                    }

                    // The next effect reads the slice this one was meant to write, so a skipped effect still has to
                    // pass the image on. Without the copy the rest of the chain works on an undefined image.
                    if (!reshadeEffect) {
                        reshadeEffect = std::make_shared<TransferEffect>(
                            pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->imageExtent,
                            firstImages, secondImages, pConfig);
                    }
                    pLogicalSwapchain->effects.push_back(reshadeEffect);
                }

                // Advance slice for the next effect, unless the current effect was in-place
                if (!isInPlace && !writesHdr) {
                    currentFakeSlice = dstSlice;
                }

                // Save state for the final effect
                if (isLast) {
                    pLogicalSwapchain->lastEffectWroteToReal = canDirectWrite;
                }
            }
            // Save the final fake slice for HDR input and TransferEffect fallback
            pLogicalSwapchain->finalFakeSlice = currentFakeSlice;
        }

        // Append HDR Output Effect (Auto HDR / Nit Calibration)
        pLogicalSwapchain->nitCalibrationEffect = mergedHdrEffect;
        if (shouldAppendHdrOutput && !bypassedAndReclaimed && !mergedHdrEffect) {
            std::vector<VkImage> hdrInputImages;
            if (effectStrings.empty()) {
                hdrInputImages = std::vector<VkImage>(
                    pLogicalSwapchain->fakeImages.begin(),
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount);
            } else {
                // Use the state tracked during the effect loop
                uint32_t lastSlice = pLogicalSwapchain->finalFakeSlice;
                hdrInputImages     = std::vector<VkImage>(
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * lastSlice,
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * (lastSlice + 1));
            }

            // Inject HDR Metadata Debug Pattern Effect if active. It writes the test pattern to hdrInputImages, which NitCalibrationEffect will then read and tone map.
            if (g_hdrDebugToolActive.load() && pLogicalSwapchain->fakeImagesHaveStorage) {
                auto debugEffect = std::make_shared<HdrDebugEffect>(
                    pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->imageExtent, hdrInputImages,
                    pConfig);
                pLogicalSwapchain->effects.push_back(debugEffect);
                Logger::debug("Injected HDR Metadata Debug Pattern Effect");
            }

            auto hdrEffect = std::make_shared<NitCalibrationEffect>(
                pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->destFormat,
                pLogicalSwapchain->imageExtent, hdrInputImages, pLogicalSwapchain->images, pConfig,
                pLogicalSwapchain->sourceColorSpace, pLogicalSwapchain->destColorSpace,
                pLogicalSwapchain->autoHdrActive, pLogicalSwapchain->hdrPeak);

            pLogicalSwapchain->effects.push_back(hdrEffect);
            pLogicalSwapchain->nitCalibrationEffect = hdrEffect.get();
            Logger::debug("Appended HDR Output Effect");
        }

        // Add a final transfer from the last fake slice to real swapchain images when the last effect didn't write directly to real images.
        if (!pLogicalSwapchain->lastEffectWroteToReal && !shouldAppendHdrOutput) {
            uint32_t transferSrcSlice =
                (bypassedAndReclaimed || effectStrings.empty()) ? 0 : pLogicalSwapchain->finalFakeSlice;
            pLogicalSwapchain->effects.push_back(
                std::shared_ptr<Effect>(new TransferEffect(
                    pLogicalDevice, pLogicalSwapchain->format, pLogicalSwapchain->imageExtent,
                    std::vector<VkImage>(
                        pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * transferSrcSlice,
                        pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount * (transferSrcSlice + 1)),
                    pLogicalSwapchain->images, pConfig)));
        }

        // Fallback if no valid effects were created
        if (pLogicalSwapchain->effects.empty()) {
            if (shouldAppendHdrOutput) {
                std::vector<VkImage> slice0Images(
                    pLogicalSwapchain->fakeImages.begin(),
                    pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount);
                pLogicalSwapchain->effects.push_back(
                    std::make_shared<NitCalibrationEffect>(
                        pLogicalDevice, pLogicalSwapchain->sourceFormat, pLogicalSwapchain->destFormat,
                        pLogicalSwapchain->imageExtent, slice0Images, pLogicalSwapchain->images, pConfig,
                        pLogicalSwapchain->sourceColorSpace, pLogicalSwapchain->destColorSpace,
                        pLogicalSwapchain->autoHdrActive, pLogicalSwapchain->hdrPeak));
                pLogicalSwapchain->nitCalibrationEffect = pLogicalSwapchain->effects.back().get();
                Logger::warn("Fallback: using NitCalibrationEffect for SDR->HDR conversion.");
            } else {
                Logger::warn("No valid effects could be created; falling back to plain transfer.");
                pLogicalSwapchain->effects.push_back(
                    std::shared_ptr<Effect>(new TransferEffect(
                        pLogicalDevice, pLogicalSwapchain->format, pLogicalSwapchain->imageExtent,
                        std::vector<VkImage>(
                            pLogicalSwapchain->fakeImages.begin(),
                            pLogicalSwapchain->fakeImages.begin() + pLogicalSwapchain->imageCount),
                        pLogicalSwapchain->images, pConfig)));
            }
        }

        VkImageView depthImageView =
            pLogicalDevice->depthImageViews.size() ? pLogicalDevice->depthImageViews[0] : VK_NULL_HANDLE;
        VkImage depthImage = pLogicalDevice->depthImageViews.size() ? pLogicalDevice->depthImages[0] : VK_NULL_HANDLE;
        VkFormat depthFormat =
            pLogicalDevice->depthImageViews.size() ? pLogicalDevice->depthFormats[0] : VK_FORMAT_UNDEFINED;

        Logger::debug("effect string count: " + std::to_string(effectStrings.size()));
        Logger::debug("effect count: " + std::to_string(pLogicalSwapchain->effects.size()));

        for (uint32_t ei = 0; ei < pLogicalSwapchain->effects.size(); ei++) {
            pLogicalSwapchain->effects[ei]->useDepthImage(depthImageView);
            pLogicalSwapchain->effects[ei]->setChainPosition(ei == 0, ei == pLogicalSwapchain->effects.size() - 1);
        }

        pLogicalSwapchain->commandBuffersEffect = allocateCommandBuffer(pLogicalDevice, pLogicalSwapchain->imageCount);
        if (swapchain != VK_NULL_HANDLE) {
            Logger::debug(
                "allocated CommandBuffers " + std::to_string(pLogicalSwapchain->commandBuffersEffect.size())
                + " for swapchain " + convertToString(swapchain));
        } else {
            Logger::debug(
                "allocated CommandBuffers " + std::to_string(pLogicalSwapchain->commandBuffersEffect.size())
                + " for swapchain (rebuild)");
        }

        // Only while the scopes are on screen: they cost memory (two 256 KiB buffers and three 256 KiB images) and two compute
        // passes per frame, for a page most users never open.
        if (scopesActivelyViewed()) {
            const auto& fakeImages = pLogicalSwapchain->fakeImages;
            const auto analyzer    = std::make_shared<FrameAnalyzer>(FrameAnalyzer::Info{
                .pLogicalDevice = pLogicalDevice,
                .extent         = pLogicalSwapchain->imageExtent,
                .game =
                    {.images = {fakeImages.begin(), fakeImages.begin() + pLogicalSwapchain->imageCount},
                     .format = pLogicalSwapchain->sourceFormat,
                     .mode   = srcCsm},
                .output =
                    {.images = pLogicalSwapchain->images,
                     .format = pLogicalSwapchain->destFormat,
                     .mode = pLogicalSwapchain->displayEncoded
                                 ? ColorSpaceMode::DISPLAY_GAMMA22
                                 : getColorSpaceMode(pLogicalSwapchain->destFormat, pLogicalSwapchain->destColorSpace)},
                .codeNits  = pLogicalSwapchain->hdrPeak.codeNits,
                .peakNits  = pLogicalSwapchain->hdrPeak.nits,
                .whiteNits = automaticWhiteNits(false)});
            analyzer->setEnabled(true);
            pLogicalSwapchain->computePasses.push_back(analyzer);
            Logger::debug("created compute passes (FrameAnalyzer)");
        }

        ChainTiming* timing = resolveTiming(
            pLogicalDevice, pLogicalSwapchain->timingMain, pConfig->getOption<bool>("effectTiming", true));
        auto tBuild = std::chrono::steady_clock::now();
        writeCommandBuffers(
            pLogicalDevice, pLogicalSwapchain, pLogicalSwapchain->effects, depthImage, depthImageView, depthFormat,
            pLogicalSwapchain->commandBuffersEffect, timing);
        if (timing) {
            timing->buildMs =
                std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - tBuild).count();
        }
        Logger::debug("wrote CommandBuffers");

        // Only create semaphores on initial setup. Rebuilds preserve them as imageCount is fixed for a given swapchain.
        if (pLogicalSwapchain->semaphores.empty()) {
            pLogicalSwapchain->semaphores = createSemaphores(pLogicalDevice, pLogicalSwapchain->imageCount);
            if (pLogicalSwapchain->semaphores.size() != pLogicalSwapchain->imageCount) {
                Logger::err(
                    "Failed to create all semaphores: expected " + std::to_string(pLogicalSwapchain->imageCount)
                    + ", got " + std::to_string(pLogicalSwapchain->semaphores.size()));
            }
            Logger::debug("created semaphores");
        }

        for (unsigned int i = 0; i < pLogicalSwapchain->imageCount; i++) {
            Logger::debug(
                std::to_string(i) + " written commandbuffer "
                + convertToString(pLogicalSwapchain->commandBuffersEffect[i]));
        }

        // Default chain for when effects are toggled off, preserved across rebuilds. When Auto HDR is active, we must still convert SDR->HDR even with effects off, lest the display receives SDR values in an HDR colorspace (teal/cyan artifact).
        if (!pLogicalSwapchain->defaultTransfer && !pLogicalSwapchain->defaultHdrEffect) {
            buildDefaultNoEffectChain(pLogicalDevice, pLogicalSwapchain, pConfig);
        }

        for (unsigned int i = 0; i < pLogicalSwapchain->imageCount; i++) {
            Logger::debug(
                std::to_string(i) + " written noEffect commandbuffer "
                + convertToString(pLogicalSwapchain->commandBuffersNoEffect[i]));
        }

        // Passthrough means handing the game its real images and skipping the fake pool entirely, only eligible when
        // nothing needs that pool: no configured effects (or effects bypassed with VRAM already reclaimed, leaving just a slice 0 transfer),
        // no HDR output effect, scopes not being viewed.
        pLogicalSwapchain->passthroughEligible =
            (effectStrings.empty() || bypassedAndReclaimed) && !shouldAppendHdrOutput && !scopesActivelyViewed();

        // Initialize ImGui Overlay eagerly while the queue is idle, the overlay renders on top of the real swapchain images, so it must use destFormat (HDR), not sourceFormat (SDR).
        if (swapchain != VK_NULL_HANDLE) {
            VkFormat overlayFormat = convertToUNORM(pLogicalSwapchain->destFormat);
            overlayManager.initOverlay(pLogicalDevice, pLogicalSwapchain, swapchain, overlayFormat, pConfig);
        }

        // Save pipeline cache only on initial setup so that we don't write to disk for every slider adjustment. The cache is already saved in vkBasalt_DestroyDevice for normal exits.
        if (swapchain != VK_NULL_HANDLE) {
            savePipelineCacheData(
                pLogicalDevice->device, pLogicalDevice->vkd, pLogicalDevice->pipelineCache,
                pLogicalDevice->pipelineCachePath);
        }
    }

    void rebuildEffectChain(
        LogicalDevice* pLogicalDevice,
        LogicalSwapchain* pLogicalSwapchain,
        Config* pConfig,
        OverlayManager& overlayManager,
        bool waitForIdle)
    {
        Logger::debug("Rebuilding effects for swapchain...");

        // Whether the configured chain is inert right now (effects toggled off and VRAM already reclaimed). getRequiredFakeSlices
        // needs it. While bypassed, the active chain is just a slice 0 transfer regardless of what "effects" holds.
        bool bypassedAndReclaimed = !g_effectsEnabled.load() && g_vramReclaimedForCurrentBypass;

        // Detect AutoHDR config changes that require a full swapchain rebuild. The real swapchain format is fixed at creation time, so toggling AutoHDR must too.
        // Compare against the request the swapchain was created with, not autoHdrActive: when the HDR mutation is
        // impossible (SDR display, X11 surface, no HDR10 format) autoHdrActive stays false and every reload or
        // live preview would otherwise recreate the swapchain.
        if (autoHdrOutdated(pConfig, pLogicalSwapchain)
            || wantsDisplayEncoding(pConfig, pLogicalSwapchain) != pLogicalSwapchain->displayEncoded) {
            Logger::debug("AutoHDR config or display changed, forcing swapchain rebuild to apply format change...");
            pLogicalSwapchain->forceSwapchainRebuild = true;

            // Reset passthrough state so the next CreateSwapchainKHR allocates fake images.
            pLogicalSwapchain->passthroughActive      = false;
            pLogicalSwapchain->passthroughTimerActive = false;
            pLogicalSwapchain->passthroughEligible    = false;

            if (!g_effectsEnabled.load() && !g_vramReclaimedForCurrentBypass) {
                g_effectsDisabledTime = std::chrono::steady_clock::now();
            }
            return;
        }

        // Always wait for the GPU to finish before freeing or resetting command buffers. Hot reloads already cause a stutter.
        // QueueWaitIdle is acceptable and prevents VUID-vkFreeCommandBuffers-pCommandBuffers-00047 and VUID-vkResetCommandBuffer-commandBuffer-00045.
        (void) waitForIdle; // Suppress unused parameter warning if we ignore it
        pLogicalDevice->vkd.QueueWaitIdle(pLogicalDevice->queue);

        auto effectStrings = pConfig->getOption<std::vector<std::string>>("effects", {});
        pruneEmptyEffectNames(effectStrings);
        bool hdrOutputNeeded = isHdrOutputNeeded(pConfig, pLogicalSwapchain);

        uint32_t requiredSlices = getRequiredFakeSlices(
            pLogicalDevice, pConfig, pLogicalSwapchain, effectStrings, hdrOutputNeeded, bypassedAndReclaimed);
        uint32_t requiredFakeImageCount = pLogicalSwapchain->imageCount * requiredSlices;

        // If the fake image pool is empty (e.g., passthrough mode reclaimed VRAM), Can't build any command buffers. Force a swapchain rebuild to reallocate the pool.
        if (pLogicalSwapchain->fakeImages.empty()) {
            Logger::debug("Effect pool is empty (passthrough active). Forcing swapchain rebuild to reallocate...");
            pLogicalSwapchain->passthroughActive      = false;
            pLogicalSwapchain->passthroughTimerActive = false;
            pLogicalSwapchain->forceSwapchainRebuild  = true;
            pLogicalSwapchain->passthroughEligible    = false;
            return;
        }

        // Chain GREW beyond allocated pool or now needs storage images, game holds old VkImage handles, so we must force the game to recreate its swapchain.
        const bool needsStorage = chainNeedsStorageImages(pLogicalDevice, pLogicalSwapchain, effectStrings);
        if (requiredFakeImageCount > pLogicalSwapchain->fakeImages.size()
            || (needsStorage && !pLogicalSwapchain->fakeImagesHaveStorage)) {
            Logger::debug(
                "Effect chain grew beyond allocated pool or needs storage images. Forcing swapchain rebuild...");
            pLogicalSwapchain->forceSwapchainRebuild = true;
            pLogicalSwapchain->passthroughEligible   = false;

            // Clear current effects to prevent using them with the undersized image pool.
            // Skip rebuildFallbackChain here to avoid QueueWaitIdle deadlocks that can occur when the game is unresponsive
            // or in a weird state. The game will recreate the swapchain, at which point a fresh, correctly sized chain will be built.
            pLogicalSwapchain->effects.clear();

            // Move compute passes to the graveyard instead of destroying them immediately.
            // The overlay may still hold scope texture descriptor sets referencing images owned by the FrameAnalyzer.
            // Destroying them now would cause use after free when the overlay renders its next frame.
            for (auto& pass : pLogicalSwapchain->computePasses) {
                pLogicalSwapchain->computePassGraveyard.push_back(pass);
            }
            pLogicalSwapchain->computePasses.clear();

            trimComputePassGraveyard(pLogicalDevice, pLogicalSwapchain);

            pLogicalSwapchain->nitCalibrationEffect = nullptr;

            return; // Wait for the game to handle VK_ERROR_OUT_OF_DATE_KHR
        }

        // Chain SHRUNK (wasting at least 1 full slice of VRAM) or no longer needs storage images. Force rebuild to reclaim.
        const uint32_t currentSlices = pLogicalSwapchain->fakeImages.size() / pLogicalSwapchain->imageCount;
        if (currentSlices > requiredSlices || (!needsStorage && pLogicalSwapchain->fakeImagesHaveStorage)) {
            Logger::debug(
                "Effect chain shrunk, wasting " + std::to_string(currentSlices - requiredSlices)
                + " slices or storage usage. Forcing swapchain rebuild to reclaim...");
            pLogicalSwapchain->forceSwapchainRebuild = true;
            // Passthrough is safe only when nothing at all needs doing: one slice, no normal effects and no HDR output.
            // The old totalEffectCount == 0 test folded HDR in through calculateTotalEffectCount; keep that meaning explicit.
            pLogicalSwapchain->passthroughEligible = (requiredSlices == 1 && effectStrings.empty() && !hdrOutputNeeded);

            rebuildFallbackChain(pLogicalDevice, pLogicalSwapchain, pConfig);
            return; // Wait for the game to handle VK_ERROR_OUT_OF_DATE_KHR
        }

        // Chain same size, rebuild in-place using existing pool. The game's cached VkImage handles remain valid.
        Logger::debug("Effect chain fits in existing pool. Rebuilding in-place...");

        // Reset the default chain so it picks up new config values (tone mapper, white point, peak nits, etc.)
        pLogicalSwapchain->defaultTransfer.reset();
        pLogicalSwapchain->defaultHdrEffect.reset();

        // Move old compute passes to the graveyard instead of destroying them immediately.
        for (auto& pass : pLogicalSwapchain->computePasses) {
            pLogicalSwapchain->computePassGraveyard.push_back(pass);
        }

        trimComputePassGraveyard(pLogicalDevice, pLogicalSwapchain);

        if (!pLogicalSwapchain->commandBuffersEffect.empty()) {
            pLogicalDevice->vkd.FreeCommandBuffers(
                pLogicalDevice->device, pLogicalDevice->commandPool, pLogicalSwapchain->commandBuffersEffect.size(),
                pLogicalSwapchain->commandBuffersEffect.data());
            pLogicalSwapchain->commandBuffersEffect.clear();
        }
        pLogicalSwapchain->effects.clear();
        pLogicalSwapchain->computePasses.clear();
        buildEffectChain(pLogicalDevice, pLogicalSwapchain, VK_NULL_HANDLE, pConfig, overlayManager);
        Logger::debug("Rebuild complete.");
    }
} // namespace vkBasalt
