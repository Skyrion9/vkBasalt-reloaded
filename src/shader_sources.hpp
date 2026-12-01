#pragma once
#include "shader_decompress.hpp"

namespace vkBasalt
{
    struct LogicalDevice;
    class Config;

    // Returns fp16 when the device enabled shaderFloat16 and neither VKBASALT_FP16=0 nor shaderFp16=off disable
    // it, else fp32. The FP32 variant is the shader as it was before FP16 variants existed. Call once at effect
    // creation; nothing here runs per frame.
    const CompressedShader& pickFp16Shader(
        LogicalDevice* pLogicalDevice, Config* pConfig, const CompressedShader& fp32, const CompressedShader& fp16);

    extern const CompressedShader cas_frag;
    extern const CompressedShader cas_fp16_frag;
    extern const CompressedShader clarity_frag;
    extern const CompressedShader clarity_fp16_frag;
    extern const CompressedShader clarityrcas_frag;
    extern const CompressedShader clarityrcas_fp16_frag;
    extern const CompressedShader crystalclear_frag;
    extern const CompressedShader crystalclear_fp16_frag;
    extern const CompressedShader deband_frag;
    extern const CompressedShader dls_frag;
    extern const CompressedShader full_screen_triangle_vert;
    extern const CompressedShader fxaa_frag;
    extern const CompressedShader lut_frag;
    extern const CompressedShader smaa_blend_frag;
    extern const CompressedShader smaa_blend_vert;
    extern const CompressedShader smaa_edge_color_frag;
    extern const CompressedShader smaa_edge_luma_frag;
    extern const CompressedShader smaa_edge_vert;
    extern const CompressedShader smaa_neighbor_frag;
    extern const CompressedShader smaa_neighbor_vert;
    extern const CompressedShader cmaa2_edges_comp;
    extern const CompressedShader cmaa2_dispatch_args_comp;
    extern const CompressedShader cmaa2_process_candidates_comp;
    extern const CompressedShader cmaa2_deferred_apply_comp;
    extern const CompressedShader cmaa2_debug_edges_comp;
    extern const CompressedShader compute_test_comp;
    extern const CompressedShader frame_accumulate_comp;
    extern const CompressedShader frame_resolve_comp;
    extern const CompressedShader nit_calibration_frag;
    extern const CompressedShader auto_hdr_accumulate_comp;
    extern const CompressedShader auto_hdr_reduce_comp;
    extern const CompressedShader hdr_debug_pattern_comp;
} // namespace vkBasalt
