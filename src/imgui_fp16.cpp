// FP16 shader controls: the per effect precision choice with a live before/after GPU time comparison (Shaders tab)
// and the global "prefer FP16" preference with its CrystalClear test (Settings tab).
#include "imgui_overlay.hpp"

#include "effect_chain.hpp"
#include "config.hpp"
#include "format.hpp"
#include "fp16_benchmark.hpp"
#include "layer_globals.hpp"
#include "logical_device.hpp"
#include "logical_swapchain.hpp"
#include "shader_sources.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace vkBasalt
{
    namespace
    {
        constexpr const char* kFp16Effects[] = {"cas", "clarity", "clarityrcas", "crystalclear"};
        constexpr float kSameWithinPercent   = 2.0f; // differences below this are reported as no change

        float median(std::vector<float> v)
        {
            if (v.empty()) return 0.0f;
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            return v[v.size() / 2];
        }

        bool isOff(const std::string& v)
        {
            return v == "off" || v == "false" || v == "0";
        }
        bool isOn(const std::string& v)
        {
            return v == "on" || v == "true" || v == "1";
        }

        const char* variantName(bool fp16)
        {
            return fp16 ? "FP16" : "FP32";
        }

        // "FP32 1.234 ms -> FP16 1.101 ms (-10.8%)", green when faster, red when slower.
        void drawDelta(bool beforeFp16, float beforeMs, bool afterFp16, float afterMs)
        {
            const float pct = beforeMs > 0.0f ? (afterMs - beforeMs) / beforeMs * 100.0f : 0.0f;
            ImVec4 color    = ImVec4(0.8f, 0.8f, 0.8f, 1.0f);
            if (pct <= -kSameWithinPercent) color = ImVec4(0.35f, 0.9f, 0.45f, 1.0f);
            if (pct >= kSameWithinPercent) color = ImVec4(0.95f, 0.4f, 0.35f, 1.0f);
            ImGui::Text(
                "%s %.3f ms  ->  %s %.3f ms", variantName(beforeFp16), beforeMs, variantName(afterFp16), afterMs);
            ImGui::SameLine();
            ImGui::TextColored(color, "(%+.1f%%)", pct);
        }

        bool envForcesVariant()
        {
            return std::getenv("VKBASALT_FP16") != nullptr;
        }
    } // namespace

    // Called once per overlay frame. Collects the raw GPU time of every effect in the main chain into a rolling
    // window and completes a pending comparison once the rebuilt chain has produced a full window.
    void ImGuiOverlay::sampleEffectTimings()
    {
        if (!m_pSwapchain || !g_effectsEnabled.load()) return;
        ChainTiming& t = m_pSwapchain->timingMain;
        if (!t.active()) return;

        if (t.generation != m_timingGeneration) {
            // Re-recorded chain: older samples belong to other pipelines.
            m_timingGeneration = t.generation;
            m_timingReadSerial = t.readSerial;
            m_timingSettle     = kFp16Settle;
            m_timingHistory.clear();
            return;
        }
        if (t.readSerial == m_timingReadSerial) return;
        m_timingReadSerial = t.readSerial;
        if (m_timingSettle > 0) {
            m_timingSettle--;
            return;
        }

        for (const TimingSlot& s : t.slots) {
            auto& hist = m_timingHistory[s.name];
            hist.push_back(s.lastGpuMs);
            if (hist.size() > kFp16Window) hist.erase(hist.begin());
        }

        Fp16Compare& c = m_fp16Cmp;
        if (!c.effect.empty() && !c.done && t.generation != c.generationAt) {
            const auto& hist = m_timingHistory[c.effect];
            if (hist.size() >= kFp16Window) {
                c.afterMs = median(hist);
                c.done    = true;
                if (const Effect* e = findEffect(*m_pSwapchain, c.effect)) c.afterFp16 = e->usesFp16();
            }
        }
    }

    void ImGuiOverlay::drawFp16EffectControl(Effect* effect)
    {
        const std::string name = effect->getName();
        if (!effectHasFp16Variant(name)) return;

        const bool supported  = m_pDevice && m_pDevice->supportsFloat16;
        const std::string key = name + "Fp16";
        const std::string cur = m_pConfig->getOption<std::string>(key, "auto");
        const bool globalPref = m_pDevice && prefersFp16(m_pDevice, m_pConfig);
        int choice            = isOn(cur) ? 1 : (isOff(cur) ? 2 : 0);

        const std::string autoLabel = std::string("Auto (global: ") + (globalPref ? "FP16" : "FP32") + ")";
        const char* labels[]        = {autoLabel.c_str(), "FP16", "FP32"};

        ImGui::Text("Shader precision");
        ImGui::SameLine();
        ImGui::BeginDisabled(!supported);
        ImGui::PushItemWidth(kSliderWidth);
        if (ImGui::Combo("##fp16_precision", &choice, labels, IM_ARRAYSIZE(labels))) {
            static const char* values[] = {"auto", "on", "off"};
            // Snapshot the current variant's window before the rebuild replaces it.
            Fp16Compare c;
            c.effect         = name;
            c.beforeFp16     = effect->usesFp16();
            const auto& hist = m_timingHistory[name];
            c.haveBefore     = hist.size() >= kFp16Window / 2;
            c.beforeMs       = median(hist);
            c.generationAt   = m_pSwapchain->timingMain.generation;
            m_fp16Cmp        = c;
            setConfigImmediate(key, values[choice], true);
            // The variant is picked when the effect is created, so the chain has to be rebuilt.
            g_triggerSoftReload = true;
        }
        ImGui::PopItemWidth();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Which shader variant this effect uses. FP16 runs part of the math in packed half precision:\n"
                "faster on GPUs with fast FP16 (AMD RDNA and later, recent NVIDIA and Intel), the same image\n"
                "within one code value. Auto follows 'Preferred precision' in the Settings tab;\n"
                "FP16 or FP32 here always wins over it. Changing it rebuilds the chain and compares the\n"
                "effect's GPU time before and after (keep the scene still for a fair comparison).");
        }

        ImGui::SameLine();
        if (!supported) {
            ImGui::TextDisabled("FP32 only: no shaderFloat16 on this GPU/driver");
        } else {
            ImGui::TextDisabled(
                "running %s%s", variantName(effect->usesFp16()),
                envForcesVariant() ? " (forced by VKBASALT_FP16)" : "");
        }

        const bool ownPass =
            std::ranges::any_of(m_pSwapchain->effects, [&](const auto& e) { return e.get() == effect; });
        if (!ownPass)
            ImGui::TextDisabled(
                "Merged into the effect before it (Settings: Approximate Merge), so it has no GPU time of its own.");

        const Fp16Compare& c = m_fp16Cmp;
        if (ownPass && supported && c.effect == name) {
            const bool timingOn = m_pConfig->getOption<bool>("effectTiming", true);
            if (!timingOn || !m_pSwapchain->timingMain.active()) {
                ImGui::TextDisabled("Turn on 'Per-effect timing' in the Stats tab to compare GPU time.");
            } else if (!c.done) {
                const size_t have = std::min(m_timingHistory[name].size(), kFp16Window);
                if (c.haveBefore) {
                    ImGui::Text(
                        "%s %.3f ms  ->  measuring %zu/%zu", variantName(c.beforeFp16), c.beforeMs, have, kFp16Window);
                } else {
                    ImGui::Text("Measuring %zu/%zu (no earlier window to compare against)", have, kFp16Window);
                }
            } else if (c.haveBefore && c.beforeFp16 != c.afterFp16) {
                drawDelta(c.beforeFp16, c.beforeMs, c.afterFp16, c.afterMs);
            } else {
                ImGui::Text("%s %.3f ms", variantName(c.afterFp16), c.afterMs);
                if (c.haveBefore && c.beforeFp16 == c.afterFp16) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(variant unchanged)");
                }
            }
        }
        ImGui::Separator();
    }

    void ImGuiOverlay::drawFp16Settings()
    {
        ImGui::Text("Shader precision");
        ImGui::Spacing();

        const bool supported = m_pDevice && m_pDevice->supportsFloat16;
        const std::string cur = m_pConfig->getOption<std::string>("shaderFp16", "auto");
        int choice            = isOn(cur) ? 1 : (isOff(cur) ? 2 : 0);

        const bool testSaysSlower =
            supported && m_pDevice->fp16Result && m_pDevice->fp16Result->verdict() == Fp16Result::Verdict::Slower;
        const char* labels[] = {testSaysSlower ? "Auto (FP32)" : "Auto (FP16)", "FP16", "FP32"};

        ImGui::BeginDisabled(!supported);
        ImGui::PushItemWidth(kSliderWidth);
        if (ImGui::Combo("Preferred precision", &choice, labels, IM_ARRAYSIZE(labels))) {
            static const char* values[] = {"auto", "on", "off"};
            setConfigImmediate("shaderFp16", values[choice], false);
            g_triggerSoftReload = true;
            if (!m_pDevice->fp16Result) g_triggerFp16Bench = true;
        }
        ImGui::PopItemWidth();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Effects with an FP16 shader variant (cas, clarity, clarityrcas, crystalclear) use it when\n"
                "their own 'Shader precision' in the Shaders tab is Auto.\n"
                "Auto uses FP16 unless the test below found it slower on this GPU, then FP32.\n"
                "A short test of CrystalClear with and without FP16 runs once by itself (about two seconds, one extra\n"
                "pass per frame). The result is saved for all games and measured again after a GPU or driver change.");
        }
        if (supported) {
            ImGui::SameLine();
            if (ImGui::Button("Test again")) g_triggerFp16Bench = true;
        }

        if (!supported) {
            ImGui::TextDisabled("This GPU/driver does not expose shaderFloat16: every effect runs FP32.");
            ImGui::Spacing();
            return;
        }
        if (envForcesVariant()) {
            ImGui::TextColored(
                ImVec4(0.95f, 0.75f, 0.3f, 1.0f),
                "VKBASALT_FP16 is set: it overrides these settings for every effect.");
        }

        const Fp16Benchmark* bench = m_pDevice->fp16Bench.get();
        if (g_triggerFp16Bench.load()) {
            ImGui::TextDisabled("Starting the CrystalClear test...");
        } else if (bench && bench->unfinished()) {
            const VkExtent2D ext = bench->extent();
            const int total      = Fp16Benchmark::kSamples * 2;
            const int done       = bench->samples(false) + bench->samples(true);
            ImGui::Text("Testing CrystalClear at %ux%u...", ext.width, ext.height);
            ImGui::ProgressBar(static_cast<float>(done) / static_cast<float>(total), ImVec2(kSliderWidth, 0));
        } else if (bench && bench->state() == Fp16Benchmark::State::Failed) {
            ImGui::TextColored(ImVec4(0.95f, 0.4f, 0.35f, 1.0f), "Test failed: %s", bench->error().c_str());
        } else if (!m_pDevice->fp16Runs.empty()) {
            ImGui::TextDisabled(
                "Unexpected result, testing again in a moment (%zu of 3 runs done)...", m_pDevice->fp16Runs.size());
        } else if (m_pDevice->fp16Result) {
            const Fp16Result& r = *m_pDevice->fp16Result;
            ImGui::Text("CrystalClear at %ux%u:", r.width, r.height);
            ImGui::SameLine();
            drawDelta(false, r.fp32Ms, true, r.fp16Ms);
            switch (r.verdict()) {
                case Fp16Result::Verdict::Faster: ImGui::TextDisabled("FP16 is faster on this GPU."); break;
                case Fp16Result::Verdict::Slower:
                    ImGui::TextDisabled("FP16 is slower on this GPU, Auto uses FP32.");
                    break;
                case Fp16Result::Verdict::Same: ImGui::TextDisabled("No meaningful difference on this GPU."); break;
            }
        } else if (m_pDevice->fp16AutoTestPending) {
            ImGui::TextDisabled("Not tested on this GPU and driver yet, the test starts by itself once effects run.");
        }

        // Per effect choices that override the preference.
        bool header = false;
        for (const char* e : kFp16Effects) {
            const std::string v = m_pConfig->getOption<std::string>(std::string(e) + "Fp16", "auto");
            if (!isOn(v) && !isOff(v)) continue;
            if (!header) {
                ImGui::TextDisabled("Overridden per effect (Shaders tab):");
                header = true;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s %s", e, isOn(v) ? "FP16" : "FP32");
        }
        ImGui::Spacing();
        ImGui::Separator();
    }

    void ImGuiOverlay::drawFastPqSetting()
    {
        bool fastPq = m_pConfig->getOption<bool>("hdrFastPq", true);
        if (ImGui::Checkbox("Fast HDR10 decode", &fastPq)) {
            setConfigImmediate("hdrFastPq", fastPq ? "true" : "false", false);
            // Baked into the pipelines as a specialization constant
            g_triggerSoftReload = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Approximates the HDR10 (PQ) curve when effects read the image of a native HDR10 game.\n"
                "Clearly cheaper for cas, dls, clarity, deband and fxaa, a bit cheaper for crystalclear, smaa and "
                "cmaa2.\n"
                "The curve is accurate to 0.03 of one 10 bit step, but filters can amplify that in single pixels.\n"
                "Turn off for the exact curve, which lut always uses. No effect in SDR games, with or without Auto "
                "HDR.");
        }
        const bool isHdr10 = m_pSwapchain
                             && getColorSpaceMode(m_pSwapchain->sourceFormat, m_pSwapchain->sourceColorSpace)
                                    == ColorSpaceMode::HDR10_PQ;
        if (!isHdr10) {
            ImGui::SameLine();
            ImGui::TextDisabled("(no effect here: this game does not output HDR10)");
        }
        ImGui::Spacing();
        ImGui::Separator();
    }
} // namespace vkBasalt
