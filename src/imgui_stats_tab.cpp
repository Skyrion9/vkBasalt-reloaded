#include "imgui_overlay.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
#include "imgui.h"
#include "imgui_impl_vulkan.h"

#include "bug_report.hpp"
#include "test_hooks.hpp"
#include "logical_device.hpp"
#include "layer_globals.hpp"
#include "logical_swapchain.hpp"
#include "game_detect.hpp"
#include "frame_analyzer.hpp"
#include "overlay_manager.hpp"
#include "config.hpp"
#include "format.hpp"
#include "keyboard_input.hpp"
#include "hdr_detect.hpp"

namespace vkBasalt
{
    // Name of effects[index] for display. An effect that also runs Clarity, applies the LUT or does the SDR to HDR conversion says so,
    // otherwise those would seem to be missing from the chain.
    static std::string effectLabel(const LogicalSwapchain& swapchain, size_t index)
    {
        const Effect* effect = swapchain.effects[index].get();
        std::string label    = effect->getName();
        for (size_t i = 0; const Effect* merged = effect->getMergedEffect(i); i++) {
            const std::string name = merged->getName();
            if (name == effect->getName()) continue; // LutEffect, its lookup is the pass itself
            label += name == "clarity" ? " + Clarity (merged)" : " + LUT (merged)";
        }
        if (effect == swapchain.nitCalibrationEffect && effect->getName() != "nitcalibration")
            label += " + HDR (merged)";
        return label;
    }

    std::string runningEffects(const LogicalSwapchain& swapchain)
    {
        std::string names;
        for (size_t i = 0; i < swapchain.effects.size(); i++)
            names += (i > 0 ? " -> " : "") + effectLabel(swapchain, i);
        return names.empty() ? "None" : names;
    }

    const char* displayServerName()
    {
        // The confirmed input backend, because Proton sets both variables even for native Wayland games
        if (isWaylandBackend()) return "Wayland";
        if (!getenv("DISPLAY")) return "Unknown";
        return getenv("WAYLAND_DISPLAY") ? "XWayland" : "X11";
    }

    void ImGuiOverlay::drawBugReportSection()
    {
        if (ImGui::Button("Save Bug Report")) {
            const BugReport report = saveBugReport(m_pDevice, m_pSwapchain, *m_pConfig);
            m_reportSaved          = report.error.empty();
            m_reportText           = m_reportSaved ? "Saved: " + report.path : "Not saved: " + report.error;
        }
        if (m_reportText.empty() && ImGui::IsItemHovered()) { // it would cover the result
            ImGui::SetTooltip(
                "Writes GPU, driver, game, effects, settings and the layer's own log into one text file.\n"
                "Your user name, home folder and computer name are left out. Nothing is sent anywhere.");
        }
        logTestWidget("Save Bug Report");
        if (m_reportText.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("Something looks wrong? This saves what a bug report needs.");
        } else {
            const ImVec4 color = m_reportSaved ? ImVec4(0.3f, 0.9f, 0.4f, 1.0f) : ImVec4(0.9f, 0.3f, 0.3f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextWrapped("%s", m_reportText.c_str());
            ImGui::PopStyleColor();
            if (m_reportSaved) ImGui::TextWrapped("Look through it, then attach it to a new issue: %s", kIssuesUrl);
        }
        ImGui::Spacing();
        ImGui::Separator();
    }

    void ImGuiOverlay::drawStatsTab()
    {
        drawBugReportSection();
        drawPerformanceSection();
        ImGui::Text("System & Display Statistics");
        ImGui::Separator();
        ImGui::Spacing();

        auto statRow = [](const char* label, const char* value) {
            ImGui::Text("%s", label);
            ImGui::SameLine(280);
            ImGui::TextColored(ImVec4(0.8f, 0.9f, 1.0f, 1.0f), "%s", value ? value : "Unknown");
        };

        if (ImGui::CollapsingHeader("Application", ImGuiTreeNodeFlags_DefaultOpen)) {
            statRow("Game", getGameDisplayName().c_str());

            char exePath[4096]  = {0};
            ssize_t len         = readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
            std::string exeName = "Unknown";
            if (len > 0) {
                exeName      = std::string(exePath, static_cast<size_t>(len));
                size_t slash = exeName.find_last_of('/');
                if (slash != std::string::npos) exeName = exeName.substr(slash + 1);
            }
            statRow("Process", exeName.c_str());
        }
        ImGui::Spacing();

        if (ImGui::CollapsingHeader("Display & Swapchain", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_pSwapchain) {
                char resBuf[32];
                snprintf(
                    resBuf, sizeof(resBuf), "%u x %u", m_pSwapchain->imageExtent.width,
                    m_pSwapchain->imageExtent.height);
                statRow("Resolution", resBuf);

                statRow("Pixel Format", formatName(m_pSwapchain->format));
                statRow("Color Space", colorSpaceName(m_pSwapchain->colorSpace));

                char imgBuf[16];
                snprintf(imgBuf, sizeof(imgBuf), "%u", m_pSwapchain->imageCount);
                statRow("Image Count", imgBuf);

                statRow("Present Mode", presentModeName(m_pSwapchain->swapchainCreateInfo.presentMode));
                statRow("Mutable Format", m_pDevice->supportsMutableFormat ? "Supported" : "Not Supported");
            } else {
                ImGui::TextDisabled("No active swapchain.");
            }
        }
        ImGui::Spacing();

        if (ImGui::CollapsingHeader("Hardware & Vulkan", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_pDevice) {
                statRow("GPU", m_pDevice->physicalDeviceProperties.deviceName);

                uint32_t apiVer = m_pDevice->physicalDeviceProperties.apiVersion;
                char apiBuf[32];
                snprintf(
                    apiBuf, sizeof(apiBuf), "%u.%u.%u", VK_VERSION_MAJOR(apiVer), VK_VERSION_MINOR(apiVer),
                    VK_VERSION_PATCH(apiVer));
                statRow("Vulkan API", apiBuf);

                uint32_t drvVer = m_pDevice->physicalDeviceProperties.driverVersion;
                char drvBuf[32];
                snprintf(
                    drvBuf, sizeof(drvBuf), "%u.%u.%u", VK_VERSION_MAJOR(drvVer), VK_VERSION_MINOR(drvVer),
                    VK_VERSION_PATCH(drvVer));
                statRow("Driver Version", drvBuf);

                uint64_t totalVRAM = 0;
                for (uint32_t i = 0; i < m_pDevice->memoryProperties.memoryHeapCount; i++) {
                    if (m_pDevice->memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                        totalVRAM += m_pDevice->memoryProperties.memoryHeaps[i].size;
                    }
                }
                char vramBuf[32];
                snprintf(
                    vramBuf, sizeof(vramBuf), "%.2f GB", static_cast<float>(totalVRAM) / (1024.0f * 1024.0f * 1024.0f));
                statRow("Total VRAM", vramBuf);
            }
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Effect Chain", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_pSwapchain) {
                statRow("Effects Active", g_effectsEnabled.load() ? "YES" : "BYPASSED");

                // Passthrough State
                const char* passthroughState = "Inactive";
                if (m_pSwapchain->passthroughActive) {
                    passthroughState = "Active (0 MB overhead)";
                } else if (m_pSwapchain->passthroughEligible) {
                    passthroughState = "Eligible (Waiting 15s)";
                }
                statRow("Passthrough", passthroughState);

                char effectCountBuf[16];
                snprintf(effectCountBuf, sizeof(effectCountBuf), "%zu", m_pSwapchain->effects.size());
                statRow("Effect Count", effectCountBuf);

                // List active effect names
                statRow("Chain Order", runningEffects(*m_pSwapchain).c_str());

                // Allocated Slices
                uint32_t slices =
                    m_pSwapchain->fakeImages.empty() ? 0 : (m_pSwapchain->fakeImages.size() / m_pSwapchain->imageCount);
                char sliceBuf[16];
                snprintf(sliceBuf, sizeof(sliceBuf), "%u", slices);
                statRow("Allocated Slices", sliceBuf);

                // Fake Image Pool (SDR/Source format)
                char fakeImgBuf[64];
                size_t fakeCount = m_pSwapchain->fakeImages.size();
                uint32_t srcBpp  = getBytesPerPixel(m_pSwapchain->sourceFormat);
                float fakePoolMB =
                    static_cast<float>(
                        fakeCount * m_pSwapchain->imageExtent.width * m_pSwapchain->imageExtent.height * srcBpp)
                    / (1024.0f * 1024.0f);
                snprintf(fakeImgBuf, sizeof(fakeImgBuf), "%zu images (%.1f MB)", fakeCount, fakePoolMB);
                statRow("Fake Image Pool", fakeImgBuf);

                // Real Image Pool (HDR/Dest format)
                uint32_t destBpp = getBytesPerPixel(m_pSwapchain->destFormat);
                float realPoolMB = static_cast<float>(
                                       m_pSwapchain->imageCount * m_pSwapchain->imageExtent.width
                                       * m_pSwapchain->imageExtent.height * destBpp)
                                   / (1024.0f * 1024.0f);
                char realImgBuf[64];
                snprintf(realImgBuf, sizeof(realImgBuf), "%u images (%.1f MB)", m_pSwapchain->imageCount, realPoolMB);
                statRow("Real Image Pool", realImgBuf);

                // Auto HDR & Metadata
                if (m_pSwapchain->autoHdrActive) {
                    statRow("Auto HDR", "Active (SDR->HDR)");
                    float targetWhite = resolveWhiteNits(m_pConfig, false);
                    float targetPeak  = m_pSwapchain->hdrPeak.nits;
                    char hdrBuf[64];
                    snprintf(hdrBuf, sizeof(hdrBuf), "White: %.0f nits | Peak: %.0f nits", targetWhite, targetPeak);
                    statRow("HDR Targets", hdrBuf);
                } else {
                    statRow("Auto HDR", "Inactive");
                }

                char computeBuf[16];
                snprintf(computeBuf, sizeof(computeBuf), "%zu", m_pSwapchain->computePasses.size());
                statRow("Compute Passes", computeBuf);
            } else {
                ImGui::TextDisabled("No active swapchain.");
            }
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Configuration", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (m_pConfig) {
                statRow("Global Config", m_pConfig->getGlobalPath().c_str());
                statRow("Per-Game Config", m_pConfig->getGamePath().c_str());
                statRow("Per-Game Overrides", m_pConfig->hasPerGameOverrides() ? "YES" : "NO");
            }
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Overlay & Environment", ImGuiTreeNodeFlags_DefaultOpen)) {
            statRow("Display Server", displayServerName());

            char uiBuf[16], curBuf[16], fontBuf[16];
            snprintf(uiBuf, sizeof(uiBuf), "%.2f", m_uiScale);
            snprintf(curBuf, sizeof(curBuf), "%.2f", m_cursorScale);
            snprintf(fontBuf, sizeof(fontBuf), "%.2f", m_fontScale);

            statRow("UI Scale", uiBuf);
            statRow("Cursor Scale", curBuf);
            statRow("Font Scale", fontBuf);
        }
    }

    void ImGuiOverlay::drawPerformanceSection()
    {
        if (!ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen)) return;

        bool timingOn = m_pConfig->getOption<bool>("effectTiming", true);
        if (ImGui::Checkbox("Per-effect timing", &timingOn)) {
            m_pConfig->setOption("effectTiming", timingOn ? "true" : "false");
            m_pConfig->savePerGame();
            // Timestamps are baked at record time, so the chain has to be re-recorded.
            g_triggerSoftReload = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Writes a timestamp pair around each effect when the command buffer is recorded.\n"
                "Toggling rebuilds the effect chain. Costs roughly 5-20 us per frame.");
        }

        if (!m_pSwapchain || !m_pSwapchain->pLogicalDevice) {
            ImGui::TextDisabled("No swapchain.");
            return;
        }

        LogicalDevice* dev = m_pSwapchain->pLogicalDevice;
        if (dev->timestampValidBits == 0) {
            ImGui::TextDisabled("GPU timestamps unsupported on this driver (timestampValidBits = 0).");
            return;
        }
        if (!timingOn) {
            ImGui::TextDisabled("Timing disabled.");
            return;
        }

        const bool mainActive = g_effectsEnabled.load();
        ChainTiming& t        = mainActive ? m_pSwapchain->timingMain : m_pSwapchain->timingBypass;

        ImGui::TextDisabled("%s chain", mainActive ? "Main" : "Bypass");

        if (!t.active() || t.slots.empty()) {
            ImGui::TextDisabled("Waiting for the first measured frame...");
            return;
        }

        ImGui::TextUnformatted("Effect");
        ImGui::SameLine(260);
        ImGui::TextUnformatted("GPU ms");
        ImGui::SameLine(350);
        ImGui::TextUnformatted("Peak");
        ImGui::SameLine(440);
        ImGui::TextUnformatted("CPU ms");
        ImGui::Separator();

        float slotSum = 0.0f;
        for (size_t i = 0; i < t.slots.size(); i++) {
            const TimingSlot& s = t.slots[i];
            slotSum += s.gpuMs;
            // Slot names stay the plain effect names, the FP16 comparison looks effects up by them. Only the main chain's
            // slots map to the effect list, followed by the compute passes.
            const bool isEffect     = mainActive && i < m_pSwapchain->effects.size();
            const std::string label = isEffect ? effectLabel(*m_pSwapchain, i) : s.name;
            ImGui::Text("%02d %s", static_cast<int>(i), label.c_str());
            ImGui::SameLine(260);
            ImGui::Text("%.3f", s.gpuMs);
            ImGui::SameLine(350);
            ImGui::Text("%.3f", s.gpuPeakMs);
            ImGui::SameLine(440);
            ImGui::Text("%.3f", s.cpuMs);
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Total (measured)");
        ImGui::SameLine(260);
        ImGui::Text("%.3f", t.totalGpuMs);
        ImGui::SameLine(440);
        ImGui::Text("%.3f", t.totalCpuMs);

        ImGui::TextDisabled("Slot sum %.3f ms   |   chain build %.1f ms (one-off)", slotSum, t.buildMs);
        ImGui::TextDisabled("Passes overlap on the GPU, so the slot sum can exceed the measured total.");
        if (!mainActive) {
            ImGui::TextDisabled("CPU is zero here: bypass slots do not map to the updated effect list.");
        }
    }
} // namespace vkBasalt
