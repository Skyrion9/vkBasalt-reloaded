#include "shader_sources.hpp"

#include "config.hpp"
#include "logical_device.hpp"
#include "logger.hpp"
#include "output_stages.hpp"

#include <cstdlib>

#include "cas.frag.h"
#include "cas_fp16.frag.h"
#include "cas_fp16_hdr.frag.h"
#include "cas_hdr.frag.h"
#include "clarity.frag.h"
#include "clarity_hdr.frag.h"
#include "clarity_fp16_hdr.frag.h"
#include "clarity_fp16.frag.h"
#include "clarityrcas.frag.h"
#include "clarityrcas_hdr.frag.h"
#include "clarityrcas_fp16_hdr.frag.h"
#include "clarityrcas_fp16.frag.h"
#include "crystalclear.frag.h"
#include "crystalclear_hdr.frag.h"
#include "crystalclear_fp16_hdr.frag.h"
#include "crystalclear_fp16.frag.h"
#include "deband.frag.h"
#include "deband_hdr.frag.h"
#include "dls.frag.h"
#include "dls_hdr.frag.h"
#include "full_screen_triangle.vert.h"
#include "fxaa.frag.h"
#include "fxaa_hdr.frag.h"
#include "lut.frag.h"
#include "lut_hdr.frag.h"
#include "smaa_blend.frag.h"
#include "smaa_edge_color.frag.h"
#include "smaa_edge_luma.frag.h"
#include "smaa_neighbor.frag.h"
#include "smaa_neighbor_hdr.frag.h"
#include "cmaa2_edges.comp.h"
#include "cmaa2_dispatch_args.comp.h"
#include "cmaa2_process_candidates.comp.h"
#include "cmaa2_deferred_apply.comp.h"
#include "cmaa2_debug_edges.comp.h"
#include "compute_test.comp.h"
#include "frame_accumulate.comp.h"
#include "frame_resolve.comp.h"
#include "imgui_overlay.vert.h"
#include "imgui_overlay.frag.h"
#include "nit_calibration.frag.h"
#include "auto_hdr_accumulate.comp.h"
#include "auto_hdr_reduce.comp.h"
#include "hdr_debug_pattern.comp.h"
#include "test_scene.frag.h"
#include "cas_lut.frag.h"
#include "cas_lut_hdr.frag.h"
#include "cas_fp16_lut.frag.h"
#include "cas_fp16_lut_hdr.frag.h"
#include "clarity_lut.frag.h"
#include "clarity_lut_hdr.frag.h"
#include "clarity_fp16_lut.frag.h"
#include "clarity_fp16_lut_hdr.frag.h"
#include "clarityrcas_lut.frag.h"
#include "clarityrcas_lut_hdr.frag.h"
#include "clarityrcas_fp16_lut.frag.h"
#include "clarityrcas_fp16_lut_hdr.frag.h"
#include "crystalclear_lut.frag.h"
#include "crystalclear_lut_hdr.frag.h"
#include "crystalclear_fp16_lut.frag.h"
#include "crystalclear_fp16_lut_hdr.frag.h"
#include "deband_lut.frag.h"
#include "deband_lut_hdr.frag.h"
#include "dls_lut.frag.h"
#include "dls_lut_hdr.frag.h"
#include "fxaa_lut.frag.h"
#include "fxaa_lut_hdr.frag.h"
#include "smaa_neighbor_lut.frag.h"
#include "smaa_neighbor_lut_hdr.frag.h"
#include "cas_clarity.frag.h"
#include "cas_clarity_hdr.frag.h"
#include "cas_clarity_lut.frag.h"
#include "cas_clarity_lut_hdr.frag.h"
#include "cas_fp16_clarity.frag.h"
#include "cas_fp16_clarity_hdr.frag.h"
#include "cas_fp16_clarity_lut.frag.h"
#include "cas_fp16_clarity_lut_hdr.frag.h"
#include "dls_clarity.frag.h"
#include "dls_clarity_hdr.frag.h"
#include "dls_clarity_lut.frag.h"
#include "dls_clarity_lut_hdr.frag.h"
#include "dls_fp16_clarity.frag.h"
#include "dls_fp16_clarity_hdr.frag.h"
#include "dls_fp16_clarity_lut.frag.h"
#include "dls_fp16_clarity_lut_hdr.frag.h"
#include "fxaa_clarity.frag.h"
#include "fxaa_clarity_hdr.frag.h"
#include "fxaa_clarity_lut.frag.h"
#include "fxaa_clarity_lut_hdr.frag.h"
#include "fxaa_fp16_clarity.frag.h"
#include "fxaa_fp16_clarity_hdr.frag.h"
#include "fxaa_fp16_clarity_lut.frag.h"
#include "fxaa_fp16_clarity_lut_hdr.frag.h"
#include "smaa_neighbor_clarity.frag.h"
#include "smaa_neighbor_clarity_hdr.frag.h"
#include "smaa_neighbor_clarity_lut.frag.h"
#include "smaa_neighbor_clarity_lut_hdr.frag.h"
#include "smaa_neighbor_fp16_clarity.frag.h"
#include "smaa_neighbor_fp16_clarity_hdr.frag.h"
#include "smaa_neighbor_fp16_clarity_lut.frag.h"
#include "smaa_neighbor_fp16_clarity_lut_hdr.frag.h"

namespace vkBasalt
{
    const CompressedShader cas_frag = {
        .data = cas_frag_zst, .compressedSize = sizeof(cas_frag_zst), .originalSize = cas_frag_spirv_size};
    const CompressedShader cas_hdr_frag = {
        .data = cas_hdr_frag_zst, .compressedSize = sizeof(cas_hdr_frag_zst), .originalSize = cas_hdr_frag_spirv_size};
    const CompressedShader cas_fp16_hdr_frag = {
        .data           = cas_fp16_hdr_frag_zst,
        .compressedSize = sizeof(cas_fp16_hdr_frag_zst),
        .originalSize   = cas_fp16_hdr_frag_spirv_size};
    const CompressedShader cas_fp16_frag = {
        .data           = cas_fp16_frag_zst,
        .compressedSize = sizeof(cas_fp16_frag_zst),
        .originalSize   = cas_fp16_frag_spirv_size};
    const CompressedShader clarity_hdr_frag = {
        .data           = clarity_hdr_frag_zst,
        .compressedSize = sizeof(clarity_hdr_frag_zst),
        .originalSize   = clarity_hdr_frag_spirv_size};
    const CompressedShader clarity_fp16_hdr_frag = {
        .data           = clarity_fp16_hdr_frag_zst,
        .compressedSize = sizeof(clarity_fp16_hdr_frag_zst),
        .originalSize   = clarity_fp16_hdr_frag_spirv_size};
    const CompressedShader clarity_frag = {
        .data = clarity_frag_zst, .compressedSize = sizeof(clarity_frag_zst), .originalSize = clarity_frag_spirv_size};
    const CompressedShader clarityrcas_hdr_frag = {
        .data           = clarityrcas_hdr_frag_zst,
        .compressedSize = sizeof(clarityrcas_hdr_frag_zst),
        .originalSize   = clarityrcas_hdr_frag_spirv_size};
    const CompressedShader clarityrcas_fp16_hdr_frag = {
        .data           = clarityrcas_fp16_hdr_frag_zst,
        .compressedSize = sizeof(clarityrcas_fp16_hdr_frag_zst),
        .originalSize   = clarityrcas_fp16_hdr_frag_spirv_size};
    const CompressedShader clarityrcas_frag = {
        .data           = clarityrcas_frag_zst,
        .compressedSize = sizeof(clarityrcas_frag_zst),
        .originalSize   = clarityrcas_frag_spirv_size};
    const CompressedShader clarity_fp16_frag = {
        .data           = clarity_fp16_frag_zst,
        .compressedSize = sizeof(clarity_fp16_frag_zst),
        .originalSize   = clarity_fp16_frag_spirv_size};
    const CompressedShader clarityrcas_fp16_frag = {
        .data           = clarityrcas_fp16_frag_zst,
        .compressedSize = sizeof(clarityrcas_fp16_frag_zst),
        .originalSize   = clarityrcas_fp16_frag_spirv_size};
    const CompressedShader crystalclear_hdr_frag = {
        .data           = crystalclear_hdr_frag_zst,
        .compressedSize = sizeof(crystalclear_hdr_frag_zst),
        .originalSize   = crystalclear_hdr_frag_spirv_size};
    const CompressedShader crystalclear_fp16_hdr_frag = {
        .data           = crystalclear_fp16_hdr_frag_zst,
        .compressedSize = sizeof(crystalclear_fp16_hdr_frag_zst),
        .originalSize   = crystalclear_fp16_hdr_frag_spirv_size};
    const CompressedShader crystalclear_frag = {
        .data           = crystalclear_frag_zst,
        .compressedSize = sizeof(crystalclear_frag_zst),
        .originalSize   = crystalclear_frag_spirv_size};
    const CompressedShader crystalclear_fp16_frag = {
        .data           = crystalclear_fp16_frag_zst,
        .compressedSize = sizeof(crystalclear_fp16_frag_zst),
        .originalSize   = crystalclear_fp16_frag_spirv_size};
    const CompressedShader deband_hdr_frag = {
        .data           = deband_hdr_frag_zst,
        .compressedSize = sizeof(deband_hdr_frag_zst),
        .originalSize   = deband_hdr_frag_spirv_size};
    const CompressedShader deband_frag = {
        .data = deband_frag_zst, .compressedSize = sizeof(deband_frag_zst), .originalSize = deband_frag_spirv_size};
    const CompressedShader dls_hdr_frag = {
        .data = dls_hdr_frag_zst, .compressedSize = sizeof(dls_hdr_frag_zst), .originalSize = dls_hdr_frag_spirv_size};
    const CompressedShader dls_frag = {
        .data = dls_frag_zst, .compressedSize = sizeof(dls_frag_zst), .originalSize = dls_frag_spirv_size};
    const CompressedShader full_screen_triangle_vert = {
        .data           = full_screen_triangle_vert_zst,
        .compressedSize = sizeof(full_screen_triangle_vert_zst),
        .originalSize   = full_screen_triangle_vert_spirv_size};
    const CompressedShader fxaa_hdr_frag = {
        .data           = fxaa_hdr_frag_zst,
        .compressedSize = sizeof(fxaa_hdr_frag_zst),
        .originalSize   = fxaa_hdr_frag_spirv_size};
    const CompressedShader fxaa_frag = {
        .data = fxaa_frag_zst, .compressedSize = sizeof(fxaa_frag_zst), .originalSize = fxaa_frag_spirv_size};
    const CompressedShader lut_hdr_frag = {
        .data = lut_hdr_frag_zst, .compressedSize = sizeof(lut_hdr_frag_zst), .originalSize = lut_hdr_frag_spirv_size};
    const CompressedShader lut_frag = {
        .data = lut_frag_zst, .compressedSize = sizeof(lut_frag_zst), .originalSize = lut_frag_spirv_size};
    const CompressedShader smaa_blend_frag = {
        .data           = smaa_blend_frag_zst,
        .compressedSize = sizeof(smaa_blend_frag_zst),
        .originalSize   = smaa_blend_frag_spirv_size};
    const CompressedShader smaa_edge_color_frag = {
        .data           = smaa_edge_color_frag_zst,
        .compressedSize = sizeof(smaa_edge_color_frag_zst),
        .originalSize   = smaa_edge_color_frag_spirv_size};
    const CompressedShader smaa_edge_luma_frag = {
        .data           = smaa_edge_luma_frag_zst,
        .compressedSize = sizeof(smaa_edge_luma_frag_zst),
        .originalSize   = smaa_edge_luma_frag_spirv_size};
    const CompressedShader smaa_neighbor_hdr_frag = {
        .data           = smaa_neighbor_hdr_frag_zst,
        .compressedSize = sizeof(smaa_neighbor_hdr_frag_zst),
        .originalSize   = smaa_neighbor_hdr_frag_spirv_size};
    const CompressedShader smaa_neighbor_frag = {
        .data           = smaa_neighbor_frag_zst,
        .compressedSize = sizeof(smaa_neighbor_frag_zst),
        .originalSize   = smaa_neighbor_frag_spirv_size};
    const CompressedShader cmaa2_edges_comp = {
        .data           = cmaa2_edges_comp_zst,
        .compressedSize = sizeof(cmaa2_edges_comp_zst),
        .originalSize   = cmaa2_edges_comp_spirv_size};
    const CompressedShader cmaa2_dispatch_args_comp = {
        .data           = cmaa2_dispatch_args_comp_zst,
        .compressedSize = sizeof(cmaa2_dispatch_args_comp_zst),
        .originalSize   = cmaa2_dispatch_args_comp_spirv_size};
    const CompressedShader cmaa2_process_candidates_comp = {
        .data           = cmaa2_process_candidates_comp_zst,
        .compressedSize = sizeof(cmaa2_process_candidates_comp_zst),
        .originalSize   = cmaa2_process_candidates_comp_spirv_size};
    const CompressedShader cmaa2_deferred_apply_comp = {
        .data           = cmaa2_deferred_apply_comp_zst,
        .compressedSize = sizeof(cmaa2_deferred_apply_comp_zst),
        .originalSize   = cmaa2_deferred_apply_comp_spirv_size};
    const CompressedShader cmaa2_debug_edges_comp = {
        .data           = cmaa2_debug_edges_comp_zst,
        .compressedSize = sizeof(cmaa2_debug_edges_comp_zst),
        .originalSize   = cmaa2_debug_edges_comp_spirv_size};
    const CompressedShader compute_test_comp = {
        .data           = compute_test_comp_zst,
        .compressedSize = sizeof(compute_test_comp_zst),
        .originalSize   = compute_test_comp_spirv_size};
    const CompressedShader frame_accumulate_comp = {
        .data           = frame_accumulate_comp_zst,
        .compressedSize = sizeof(frame_accumulate_comp_zst),
        .originalSize   = frame_accumulate_comp_spirv_size};
    const CompressedShader frame_resolve_comp = {
        .data           = frame_resolve_comp_zst,
        .compressedSize = sizeof(frame_resolve_comp_zst),
        .originalSize   = frame_resolve_comp_spirv_size};
    const CompressedShader imgui_overlay_vert = {
        .data           = imgui_overlay_vert_zst,
        .compressedSize = sizeof(imgui_overlay_vert_zst),
        .originalSize   = imgui_overlay_vert_spirv_size};

    const CompressedShader imgui_overlay_frag = {
        .data           = imgui_overlay_frag_zst,
        .compressedSize = sizeof(imgui_overlay_frag_zst),
        .originalSize   = imgui_overlay_frag_spirv_size};

    const CompressedShader nit_calibration_frag = {
        .data           = nit_calibration_frag_zst,
        .compressedSize = sizeof(nit_calibration_frag_zst),
        .originalSize   = nit_calibration_frag_spirv_size};
    const CompressedShader auto_hdr_accumulate_comp = {
        .data           = auto_hdr_accumulate_comp_zst,
        .compressedSize = sizeof(auto_hdr_accumulate_comp_zst),
        .originalSize   = auto_hdr_accumulate_comp_spirv_size};
    const CompressedShader auto_hdr_reduce_comp = {
        .data           = auto_hdr_reduce_comp_zst,
        .compressedSize = sizeof(auto_hdr_reduce_comp_zst),
        .originalSize   = auto_hdr_reduce_comp_spirv_size};
    const CompressedShader hdr_debug_pattern_comp = {
        .data           = hdr_debug_pattern_comp_zst,
        .compressedSize = sizeof(hdr_debug_pattern_comp_zst),
        .originalSize   = hdr_debug_pattern_comp_spirv_size};

#define SHADER(name) \
    const CompressedShader name = { \
        .data = name##_zst, .compressedSize = sizeof(name##_zst), .originalSize = name##_spirv_size}
    SHADER(cas_lut_frag);
    SHADER(cas_lut_hdr_frag);
    SHADER(cas_fp16_lut_frag);
    SHADER(cas_fp16_lut_hdr_frag);
    SHADER(clarity_lut_frag);
    SHADER(clarity_lut_hdr_frag);
    SHADER(clarity_fp16_lut_frag);
    SHADER(clarity_fp16_lut_hdr_frag);
    SHADER(clarityrcas_lut_frag);
    SHADER(clarityrcas_lut_hdr_frag);
    SHADER(clarityrcas_fp16_lut_frag);
    SHADER(clarityrcas_fp16_lut_hdr_frag);
    SHADER(crystalclear_lut_frag);
    SHADER(crystalclear_lut_hdr_frag);
    SHADER(crystalclear_fp16_lut_frag);
    SHADER(crystalclear_fp16_lut_hdr_frag);
    SHADER(deband_lut_frag);
    SHADER(deband_lut_hdr_frag);
    SHADER(dls_lut_frag);
    SHADER(dls_lut_hdr_frag);
    SHADER(fxaa_lut_frag);
    SHADER(fxaa_lut_hdr_frag);
    SHADER(smaa_neighbor_lut_frag);
    SHADER(smaa_neighbor_lut_hdr_frag);
    SHADER(test_scene_frag);
#undef SHADER

    namespace
    {
        // -1 = none, 0 = force FP32, 1 = force FP16
        thread_local int t_forcedFp16Variant = -1;

        bool isOffValue(const std::string& v)
        {
            return v == "off" || v == "false" || v == "0";
        }
        bool isOnValue(const std::string& v)
        {
            return v == "on" || v == "true" || v == "1";
        }
    } // namespace

    ScopedFp16Variant::ScopedFp16Variant(bool fp16)
    {
        t_forcedFp16Variant = fp16 ? 1 : 0;
    }
    ScopedFp16Variant::~ScopedFp16Variant()
    {
        t_forcedFp16Variant = -1;
    }

    bool effectHasFp16Variant(const std::string& effectName)
    {
        return effectName == "cas" || effectName == "clarity" || effectName == "clarityrcas"
               || effectName == "crystalclear";
    }

    bool prefersFp16(const LogicalDevice* pLogicalDevice, Config* pConfig)
    {
        const auto preference = pConfig->getOption<std::string>("shaderFp16", "auto");
        if (isOnValue(preference)) return true;
        if (isOffValue(preference)) return false;
        const auto& result = pLogicalDevice->fp16Result;
        return !result || result->verdict() != Fp16Result::Verdict::Slower;
    }

    bool wantsFp16(LogicalDevice* pLogicalDevice, Config* pConfig, const std::string& effectName)
    {
        if (!pLogicalDevice || !pLogicalDevice->supportsFloat16) return false;
        if (t_forcedFp16Variant >= 0) return t_forcedFp16Variant == 1;
        // The env var wins over the config so test scripts can measure both variants on one build.
        if (const char* env = std::getenv("VKBASALT_FP16")) return env[0] != '0';
        if (!pConfig) return true;
        // Per effect choice first, regardless of the global preference.
        const auto perEffect = pConfig->getOption<std::string>(effectName + "Fp16", "auto");
        if (isOnValue(perEffect)) return true;
        if (isOffValue(perEffect)) return false;
        return prefersFp16(pLogicalDevice, pConfig);
    }

#define CLARITY_SHADER(name) \
    {.data = name##_zst, .compressedSize = sizeof(name##_zst), .originalSize = name##_spirv_size}
    namespace
    {
        // The variants that also run Clarity: [effect][FP16][output stages: none, HDR, LUT, both]
        const CompressedShader kClarityShaders[4][2][4] = {
            {
                {CLARITY_SHADER(cas_clarity_frag), CLARITY_SHADER(cas_clarity_hdr_frag),
                 CLARITY_SHADER(cas_clarity_lut_frag), CLARITY_SHADER(cas_clarity_lut_hdr_frag)},
                {CLARITY_SHADER(cas_fp16_clarity_frag), CLARITY_SHADER(cas_fp16_clarity_hdr_frag),
                 CLARITY_SHADER(cas_fp16_clarity_lut_frag), CLARITY_SHADER(cas_fp16_clarity_lut_hdr_frag)},
            },
            {
                {CLARITY_SHADER(dls_clarity_frag), CLARITY_SHADER(dls_clarity_hdr_frag),
                 CLARITY_SHADER(dls_clarity_lut_frag), CLARITY_SHADER(dls_clarity_lut_hdr_frag)},
                {CLARITY_SHADER(dls_fp16_clarity_frag), CLARITY_SHADER(dls_fp16_clarity_hdr_frag),
                 CLARITY_SHADER(dls_fp16_clarity_lut_frag), CLARITY_SHADER(dls_fp16_clarity_lut_hdr_frag)},
            },
            {
                {CLARITY_SHADER(fxaa_clarity_frag), CLARITY_SHADER(fxaa_clarity_hdr_frag),
                 CLARITY_SHADER(fxaa_clarity_lut_frag), CLARITY_SHADER(fxaa_clarity_lut_hdr_frag)},
                {CLARITY_SHADER(fxaa_fp16_clarity_frag), CLARITY_SHADER(fxaa_fp16_clarity_hdr_frag),
                 CLARITY_SHADER(fxaa_fp16_clarity_lut_frag), CLARITY_SHADER(fxaa_fp16_clarity_lut_hdr_frag)},
            },
            {
                {CLARITY_SHADER(smaa_neighbor_clarity_frag), CLARITY_SHADER(smaa_neighbor_clarity_hdr_frag),
                 CLARITY_SHADER(smaa_neighbor_clarity_lut_frag), CLARITY_SHADER(smaa_neighbor_clarity_lut_hdr_frag)},
                {CLARITY_SHADER(smaa_neighbor_fp16_clarity_frag), CLARITY_SHADER(smaa_neighbor_fp16_clarity_hdr_frag),
                 CLARITY_SHADER(smaa_neighbor_fp16_clarity_lut_frag),
                 CLARITY_SHADER(smaa_neighbor_fp16_clarity_lut_hdr_frag)},
            },
        };
    } // namespace

    const CompressedShader& pickClarityShader(ClarityHost host, const OutputStages& stages)
    {
        const bool fp16 = stages.clarity->usesFp16();
        Logger::debug("shader variant: " + std::string(fp16 ? "fp16" : "fp32") + " for the merged clarity");
        return kClarityShaders[static_cast<size_t>(host)][fp16 ? 1 : 0][(stages.lut ? 2 : 0) + (stages.hdr ? 1 : 0)];
    }

#undef CLARITY_SHADER

    const CompressedShader& pickOutputShader(
        const OutputStages& stages,
        const CompressedShader& plain,
        const CompressedShader& hdr,
        const CompressedShader& lut,
        const CompressedShader& lutHdr)
    {
        if (stages.lut) return stages.hdr ? lutHdr : lut;
        return stages.hdr ? hdr : plain;
    }

    const CompressedShader& pickFp16Shader(
        LogicalDevice* pLogicalDevice,
        Config* pConfig,
        const std::string& effectName,
        const CompressedShader& fp32,
        const CompressedShader& fp16,
        bool* usesFp16)
    {
        const bool use = wantsFp16(pLogicalDevice, pConfig, effectName);
        if (usesFp16) *usesFp16 = use;
        Logger::debug("shader variant: " + std::string(use ? "fp16" : "fp32") + " for " + effectName);
        return use ? fp16 : fp32;
    }
} // namespace vkBasalt
