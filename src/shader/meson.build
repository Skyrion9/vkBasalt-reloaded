shader_src = [
    'cas.frag.glsl',
    'clarity.frag.glsl',
    'clarityrcas.frag.glsl',
    'crystalclear.frag.glsl',
    'deband.frag.glsl',
    'dls.frag.glsl',
    'full_screen_triangle.vert.glsl',
    'fxaa.frag.glsl',
    'lut.frag.glsl',
    'smaa_blend.frag.glsl',
    'smaa_edge_color.frag.glsl',
    'smaa_edge_luma.frag.glsl',
    'smaa_neighbor.frag.glsl',
    'cmaa2_edges.comp.glsl',
    'cmaa2_dispatch_args.comp.glsl',
    'cmaa2_process_candidates.comp.glsl',
    'cmaa2_deferred_apply.comp.glsl',
    'cmaa2_debug_edges.comp.glsl',
    'compute_test.comp.glsl',
    'frame_accumulate.comp.glsl',
    'frame_resolve.comp.glsl',
    'nit_calibration.frag.glsl',
    'auto_hdr_accumulate.comp.glsl',
    'auto_hdr_reduce.comp.glsl',
    'hdr_debug_pattern.comp.glsl',
    'imgui_overlay.vert.glsl',
    'imgui_overlay.frag.glsl',
    'test_scene.frag.glsl',
]

# Shaders that also get an FP16 variant (compiled again with VKB_FP16, see precision16.h). Each must be in
# shader_src too. Effects pick the variant at creation through pickFp16Shader (shader_sources.hpp).
shader_fp16_src = [
    'cas.frag.glsl',
    'clarity.frag.glsl',
    'clarityrcas.frag.glsl',
    'crystalclear.frag.glsl',
]

# Shaders that also get variants converting to HDR10 themselves (VKB_HDR_OUTPUT, see hdr_output.h), used when the effect
# runs last under Auto HDR or in a native HDR10 or scRGB game. FP16 shaders get an FP16 one as well.
shader_hdr_src = [
    'cas.frag.glsl',
    'clarity.frag.glsl',
    'clarityrcas.frag.glsl',
    'crystalclear.frag.glsl',
    'deband.frag.glsl',
    'dls.frag.glsl',
    'fxaa.frag.glsl',
    'lut.frag.glsl',
    'smaa_neighbor.frag.glsl',
]

# Shaders that also get variants doing the color lookup of a LUT effect right after them (VKB_LUT_OUTPUT, see lut_output.h).
# Each must be in shader_hdr_src too, which gives it one with both.
shader_lut_src = [
    'cas.frag.glsl',
    'clarity.frag.glsl',
    'clarityrcas.frag.glsl',
    'crystalclear.frag.glsl',
    'deband.frag.glsl',
    'dls.frag.glsl',
    'fxaa.frag.glsl',
    'smaa_neighbor.frag.glsl',
]

# Shaders that also get variants running the Clarity effect that comes right after them (VKB_CLARITY_OUTPUT, see clarity_filter.h),
# each with FP32 and FP16 and with every combination of the two above. Each must be in shader_lut_src too.
shader_clarity_src = [
    'cas.frag.glsl',
    'dls.frag.glsl',
    'fxaa.frag.glsl',
    'smaa_neighbor.frag.glsl',
]

# 1. Find the required external programs
glsl_compiler   = find_program('glslang', 'glslangValidator')
spirv_optimizer = find_program('spirv-opt')

# 2. Resolve the SPIR-V/Vulkan target environment
spirv_target_opt = get_option('spirv_target')

if spirv_target_opt == 'auto'
    # Probe glslang from highest to lowest; keep the first target it accepts.
    probe_shader    = meson.current_source_dir() / 'probe.vert.glsl'
    spirv_target    = ''
    candidate_list  = ['vulkan1.4', 'vulkan1.3', 'vulkan1.2', 'vulkan1.1', 'vulkan1.0']

    foreach candidate : candidate_list
        if spirv_target == ''
            probe = run_command(glsl_compiler, '--target-env', candidate, '-V',
                                probe_shader, '-o', '/dev/null', check: false)
            if probe.returncode() == 0
                spirv_target = candidate
            endif
        endif
    endforeach

    if spirv_target == ''
        spirv_target = 'vulkan1.0'
        warning('Could not probe a supported glslang target; falling back to ' + spirv_target)
    endif
else
    spirv_target = spirv_target_opt
endif

message('Shader SPIR-V target environment: ' + spirv_target)

# 3. Common includes that shaders depend on. Ensure rebuilds on changes.
shader_includes = files(
    'cmaa2_common.glsl',
    'color_space.h', 'hdr_output.h', 'hdr_output_begin.h', 'hdr_output_end.h', 'lut_output.h',
    'clarity_filter.h', 'filter_math.h',
    'precision16.h',
    'smaa_settings.h',
    'smaa.h',
    'fxaa3_11.h',
)

# 4. Build the list of expected output headers
shader_h_names = []
foreach shader : shader_src
    shader_h_names += shader.replace('.glsl', '.h')
endforeach
foreach shader : shader_fp16_src
    parts = shader.split('.')
    shader_h_names += parts[0] + '_fp16.' + parts[1] + '.h'
endforeach
foreach shader : shader_hdr_src
    parts = shader.split('.')
    shader_h_names += parts[0] + '_hdr.' + parts[1] + '.h'
    if shader in shader_fp16_src
        shader_h_names += parts[0] + '_fp16_hdr.' + parts[1] + '.h'
    endif
endforeach
foreach shader : shader_lut_src
    parts = shader.split('.')
    foreach variant : (shader in shader_fp16_src) ? ['_lut', '_lut_hdr', '_fp16_lut', '_fp16_lut_hdr'] : ['_lut', '_lut_hdr']
        shader_h_names += parts[0] + variant + '.' + parts[1] + '.h'
    endforeach
endforeach
foreach shader : shader_clarity_src
    parts = shader.split('.')
    foreach precision : ['', '_fp16']
        foreach variant : ['', '_hdr', '_lut', '_lut_hdr']
            shader_h_names += parts[0] + precision + '_clarity' + variant + '.' + parts[1] + '.h'
        endforeach
    endforeach
endforeach
shader_outputs = shader_h_names + ['shader_dict.h']

# 5. Compress textures
compress_textures_script = find_program('compress_textures.sh')

texture_data_cpp = custom_target('texture_data_cpp',
    input : ['AreaTex.h', 'SearchTex.h'],
    output : ['texture_data.cpp'],
    command : [
        compress_textures_script,
        zstd_cli.full_path(),
        '@OUTDIR@',
        '@INPUT0@',
        '@INPUT1@'
    ],
)

# 6. Single custom_target replaces the per file generator. This allows the script to train a shared zstd dictionary for all SPIR-V files.
shader_include = custom_target('shader_headers',
    input : shader_src,
    output : shader_outputs,
    command : [
        find_program('build_shaders.sh'),
        glsl_compiler.full_path(),
        spirv_optimizer.full_path(),
        spirv_target,
        zstd_cli.full_path(),
        '@OUTDIR@',
        ','.join(shader_fp16_src),
        ','.join(shader_hdr_src),
        ','.join(shader_lut_src),
        ','.join(shader_clarity_src),
        '@INPUT@'
    ],
    depend_files : shader_includes,
)
