#pragma once
#include "shader_decompress.hpp"

#include <string>

namespace vkBasalt
{
    struct LogicalDevice;
    class Config;
    struct OutputStages;

    // Effects that ship an FP16 shader variant (shader_fp16_src in src/shader/meson.build).
    bool effectHasFp16Variant(const std::string& effectName);

    // The global preference shaderFp16 = on|off|auto. Auto (default) uses FP16 unless the FP16 test found it slower on this GPU
    // and driver.
    bool prefersFp16(const LogicalDevice* pLogicalDevice, Config* pConfig);

    // Whether effectName would run its FP16 variant. Order: a forced variant (benchmark), VKBASALT_FP16=0|1 (tests),
    // the per effect key <effect>Fp16 = on|off, the global preference (prefersFp16), and finally device support: without shaderFloat16 the answer is always false.
    bool wantsFp16(LogicalDevice* pLogicalDevice, Config* pConfig, const std::string& effectName);

    // Returns fp16 when wantsFp16, else fp32 (the shader as it was before FP16 variants existed), and reports the
    // choice through usesFp16. Call once at effect creation; nothing here runs per frame.
    const CompressedShader& pickFp16Shader(
        LogicalDevice* pLogicalDevice,
        Config* pConfig,
        const std::string& effectName,
        const CompressedShader& fp32,
        const CompressedShader& fp16,
        bool* usesFp16 = nullptr);

    // Picks the variant of a shader that does the given output stages itself (see hdr_output_begin.h).
    const CompressedShader& pickOutputShader(
        const OutputStages& stages,
        const CompressedShader& plain,
        const CompressedShader& hdr,
        const CompressedShader& lut,
        const CompressedShader& lutHdr);

    // The effects that can run a Clarity effect right after them, see effectSupportsClarityOutput. Order as in kClarityShaders
    enum class ClarityHost { Cas, Dls, Fxaa, Smaa };

    // Picks the variant of host's shader that runs stages.clarity and does the other output stages
    const CompressedShader& pickClarityShader(ClarityHost host, const OutputStages& stages);

    // Forces the variant of effects created on this thread while alive (Fp16Benchmark builds one effect per
    // variant). Thread local, so a chain built on another thread at the same time is unaffected.
    class ScopedFp16Variant
    {
    public:
        explicit ScopedFp16Variant(bool fp16);
        ~ScopedFp16Variant();
        ScopedFp16Variant(const ScopedFp16Variant&)            = delete;
        ScopedFp16Variant& operator=(const ScopedFp16Variant&) = delete;
    };

    extern const CompressedShader cas_frag;
    extern const CompressedShader cas_fp16_frag;
    extern const CompressedShader cas_hdr_frag;
    extern const CompressedShader cas_fp16_hdr_frag;
    extern const CompressedShader clarity_frag;
    extern const CompressedShader clarity_hdr_frag;
    extern const CompressedShader clarity_fp16_hdr_frag;
    extern const CompressedShader clarity_fp16_frag;
    extern const CompressedShader clarityrcas_frag;
    extern const CompressedShader clarityrcas_hdr_frag;
    extern const CompressedShader clarityrcas_fp16_hdr_frag;
    extern const CompressedShader clarityrcas_fp16_frag;
    extern const CompressedShader crystalclear_frag;
    extern const CompressedShader crystalclear_hdr_frag;
    extern const CompressedShader crystalclear_fp16_hdr_frag;
    extern const CompressedShader crystalclear_fp16_frag;
    extern const CompressedShader deband_frag;
    extern const CompressedShader deband_hdr_frag;
    extern const CompressedShader dls_frag;
    extern const CompressedShader dls_hdr_frag;
    extern const CompressedShader full_screen_triangle_vert;
    extern const CompressedShader fxaa_frag;
    extern const CompressedShader fxaa_hdr_frag;
    extern const CompressedShader lut_frag;
    extern const CompressedShader lut_hdr_frag;
    extern const CompressedShader smaa_blend_frag;
    extern const CompressedShader smaa_edge_color_frag;
    extern const CompressedShader smaa_edge_luma_frag;
    extern const CompressedShader smaa_neighbor_frag;
    extern const CompressedShader smaa_neighbor_hdr_frag;
    extern const CompressedShader cmaa2_edges_comp;
    extern const CompressedShader cmaa2_dispatch_args_comp;
    extern const CompressedShader cmaa2_process_candidates_comp;
    extern const CompressedShader cmaa2_deferred_apply_comp;
    extern const CompressedShader cmaa2_debug_edges_comp;
    extern const CompressedShader compute_test_comp;
    extern const CompressedShader frame_accumulate_comp;
    extern const CompressedShader frame_resolve_comp;
    extern const CompressedShader imgui_overlay_vert;
    extern const CompressedShader imgui_overlay_frag;
    extern const CompressedShader nit_calibration_frag;
    extern const CompressedShader auto_hdr_accumulate_comp;
    extern const CompressedShader auto_hdr_reduce_comp;
    extern const CompressedShader hdr_debug_pattern_comp;
    extern const CompressedShader test_scene_frag;
    extern const CompressedShader cas_lut_frag;
    extern const CompressedShader cas_lut_hdr_frag;
    extern const CompressedShader cas_fp16_lut_frag;
    extern const CompressedShader cas_fp16_lut_hdr_frag;
    extern const CompressedShader clarity_lut_frag;
    extern const CompressedShader clarity_lut_hdr_frag;
    extern const CompressedShader clarity_fp16_lut_frag;
    extern const CompressedShader clarity_fp16_lut_hdr_frag;
    extern const CompressedShader clarityrcas_lut_frag;
    extern const CompressedShader clarityrcas_lut_hdr_frag;
    extern const CompressedShader clarityrcas_fp16_lut_frag;
    extern const CompressedShader clarityrcas_fp16_lut_hdr_frag;
    extern const CompressedShader crystalclear_lut_frag;
    extern const CompressedShader crystalclear_lut_hdr_frag;
    extern const CompressedShader crystalclear_fp16_lut_frag;
    extern const CompressedShader crystalclear_fp16_lut_hdr_frag;
    extern const CompressedShader deband_lut_frag;
    extern const CompressedShader deband_lut_hdr_frag;
    extern const CompressedShader dls_lut_frag;
    extern const CompressedShader dls_lut_hdr_frag;
    extern const CompressedShader fxaa_lut_frag;
    extern const CompressedShader fxaa_lut_hdr_frag;
    extern const CompressedShader smaa_neighbor_lut_frag;
    extern const CompressedShader smaa_neighbor_lut_hdr_frag;
} // namespace vkBasalt
