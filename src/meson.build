subdir('shader')
subdir('reshade')

vkBasalt_src = [
    'basalt.cpp',
    'buffer.cpp',
    'command_buffer.cpp',
    'config.cpp',
    'descriptor_set.cpp',
    'effect_cas.cpp',
    'effect_clarity.cpp',
    'effect_clarityrcas.cpp',
    'effect_crystalclear.cpp',
    'crystalclear_presets.cpp',
    'crystalclear_params.cpp',
    'effect.cpp',
    'effect_deband.cpp',
    'effect_dls.cpp',
    'effect_fxaa.cpp',
    'effect_lut.cpp',
    'effect_reshade.cpp',
    'effect_params.cpp',
    'effect_simple.cpp',
    'effect_smaa.cpp',
    'effect_cmaa2.cpp',
    'effect_hdr_debug.cpp',
    'effect_transfer.cpp',
    'effect_chain.cpp',
    'effect_timing.cpp',
    'fp16_benchmark.cpp',
    'fp16_result.cpp',
    'simple_compute_pass.cpp',
    'compute_test_pass.cpp',
    'frame_analyzer.cpp',
    'effect_nit_calibration.cpp',
    'auto_hdr_analyzer.cpp',
    'auto_hdr_curve.cpp',
    'hdr_detect.cpp',
    'surface_color.cpp',
    'fragment_specialization.cpp',
    'hdr_jpeg.cpp',
    'jpeg_writer.c',
    'hdr_output.cpp',
    'display_info.cpp',
    'fake_image_tracker.cpp',
    'fake_swapchain.cpp',
    'format.cpp',
    'framebuffer.cpp',
    'graphics_pipeline.cpp',
    'image.cpp',
    'image_view.cpp',
    'imgui_overlay.cpp',
    'imgui_fp16.cpp',
    'overlay_manager.cpp',
    'imgui_stats_tab.cpp',
    'imgui_style_tab.cpp',
    'imgui_presets_tab.cpp',
    'imgui_settings_tab.cpp',
    'imgui_autohdr_tab.cpp',
    'imgui_scopes.cpp',
    'imgui_fxaa_notice.cpp',
    'imgui_hdr_status.cpp',
    'imgui_hdr_pipeline.cpp',
    'imgui_shaders_tab.cpp',
    'imgui_theme.cpp',
    'imgui_widgets.cpp',
    'imgui_file_browser.cpp',
    'imgui_input.cpp',
    'hooks_image.cpp',
    'hooks_surface.cpp',
    'test_hooks.cpp',
    'test_scene.cpp',
    'effect_registry.cpp',
    'game_launchers.cpp',
    'md5.cpp',
    'game_detect.cpp',
    'keyboard_input.cpp',
    'keyboard_input_wayland.cpp',
    'hotkey_manager.cpp',
    'pipeline_cache.cpp',
    'layer_globals.cpp',
    'logger.cpp',
    'logical_swapchain.cpp',
    'lut_cube.cpp',
    'clarity_stage.cpp',
    'lut_stage.cpp',
    'memory.cpp',
    'renderpass.cpp',
    'queue_lock.cpp',
    'reshade_uniforms.cpp',
    'sampler.cpp',
    'shader.cpp',
    'screenshot.cpp',
    'color_math.cpp',
    'shader_decompress.cpp',
    'shader_sources.cpp',
    'stb_image.c',
    'stb_image_resize.c',
    'stb_image_write.c',
    'share_page.cpp',
    'user_presets.cpp',
    'util.cpp',
    'vkdispatch.cpp',
]

x11_dep = dependency('x11')
xrandr_dep = dependency('xrandr')
wayland_client_dep = dependency('wayland-client')
xkbcommon_dep = dependency('xkbcommon')
vulkan_dep = dependency('vulkan')
tinyexr_dep = subproject('tinyexr').get_variable('tinyexr_dep')
mozjpeg_dep = subproject('mozjpeg').get_variable('mozjpeg_dep')
libultrahdr_dep = subproject('libultrahdr').get_variable('libultrahdr_dep')

# Wayland Protocol Generation
wayland_protocols_dep = dependency('wayland-protocols')
wayland_scanner_dep = dependency('wayland-scanner')

wayland_scanner = find_program(wayland_scanner_dep.get_variable('wayland_scanner'))
wl_protocol_dir = wayland_protocols_dep.get_variable('pkgdatadir')

relative_pointer_xml = wl_protocol_dir / 'unstable/relative-pointer/relative-pointer-unstable-v1.xml'

relative_pointer_header = custom_target('relative-pointer-client-header',
  input: relative_pointer_xml,
  output: 'relative-pointer-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])

relative_pointer_code = custom_target('relative-pointer-private-code',
  input: relative_pointer_xml,
  output: 'relative-pointer-private-code.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])

# Add generated files to sources
vkBasalt_src += [relative_pointer_header, relative_pointer_code]

# xdg-output: logical size of each output, used to map surface coordinates to swapchain pixels.
xdg_output_xml = wl_protocol_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml'

xdg_output_header = custom_target('xdg-output-client-header',
  input: xdg_output_xml,
  output: 'xdg-output-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])

xdg_output_code = custom_target('xdg-output-private-code',
  input: xdg_output_xml,
  output: 'xdg-output-private-code.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])

vkBasalt_src += [xdg_output_header, xdg_output_code]

# color-management: peak and SDR white of the display the game is on. Needs wayland-protocols 1.41, older ones build without it.
color_management_xml = wl_protocol_dir / 'staging/color-management/color-management-v1.xml'
color_management_args = []

if import('fs').exists(color_management_xml)
  color_management_header = custom_target('color-management-client-header',
    input: color_management_xml,
    output: 'color-management-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])

  color_management_code = custom_target('color-management-private-code',
    input: color_management_xml,
    output: 'color-management-private-code.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])

  vkBasalt_src += [color_management_header, color_management_code]
  color_management_args += '-DVKB_HAS_COLOR_MANAGEMENT'
endif

# The presets players shared. Runs on every build, so that a new file needs no new configuration.
vkBasalt_src += custom_target('user_presets_pack',
    output: 'user_presets_pack.cpp',
    command: [find_program('pack_user_presets.sh'), meson.project_source_root() / 'presets', '@OUTPUT@'],
    build_always_stale: true)

conf_paths = configuration_data()
conf_paths.set_quoted('SYSCONFDIR', join_paths(get_option('prefix'), get_option('sysconfdir')))
conf_paths.set_quoted('DATADIR', join_paths(get_option('prefix'), get_option('datadir')))

configure_file(output: 'config_paths.hpp',
               configuration : conf_paths)

# The commit, for bug reports. A source archive has no .git, asking anyway could find the repository of a package around it.
if import('fs').exists(meson.project_source_root() / '.git')
    version_header = vcs_tag(input: 'version.hpp.in', output: 'version.hpp', fallback: 'unknown commit',
        command: ['git', 'describe', '--always', '--dirty', '--tags', '--long', '--abbrev=10'])
else
    version_header = configure_file(input: 'version.hpp.in', output: 'version.hpp',
        configuration: {'VCS_TAG': 'unknown commit, built without git'})
endif
vkBasalt_src += ['bug_report.cpp', 'report_privacy.cpp', version_header]

# X11/X.h contains macro definitions (e.g. None) that conflict with the rest of the codebase when Meson --unity=on merges translation units.
# Isolating it in a static_library prevents the collision.
keyboard_input_x11_lib = static_library('keyboard_input_x11',
    'keyboard_input_x11.cpp',
    # This file needs X11 macros visible, no RTTI stripping
    cpp_args: ['-Wno-unknown-pragmas'],
    dependencies: [imgui_dep],
)

shared_library(meson.project_name(), 
    vkBasalt_src, shader_include, texture_data_cpp,
    link_with: [keyboard_input_x11_lib],
    include_directories : vkBasalt_include_path,
    cpp_args : color_management_args,
    dependencies : [x11_dep, xrandr_dep, reshade_dep, wayland_client_dep, xkbcommon_dep,
                    imgui_dep, vulkan_dep, tinyexr_dep, mozjpeg_dep, libultrahdr_dep, zstd_dep],
    gnu_symbol_visibility: 'hidden',
    install : true,
    install_dir : lib_dir)
