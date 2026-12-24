# Developer tools, built only with -Dtools=true. Not installed.
executable('vkbasalt-image-diff',
    'image_diff.cpp',
    dependencies: [subproject('tinyexr').get_variable('tinyexr_dep')],
    install: false)

# Pictures for test_pictures.sh. Vulkan is only needed for the format names.
executable('vkbasalt-test-picture',
    'test_picture.cpp',
    dependencies: [subproject('tinyexr').get_variable('tinyexr_dep'), dependency('vulkan').partial_dependency(compile_args: true, includes: true)],
    install: false)

# Test game for test_hdr_formats.sh
if color_management_args.length() > 0
xdg_shell_xml = wl_protocol_dir / 'stable/xdg-shell/xdg-shell.xml'
xdg_shell_header = custom_target('xdg-shell-client-header',
    input: xdg_shell_xml,
    output: 'xdg-shell-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
xdg_shell_code = custom_target('xdg-shell-private-code',
    input: xdg_shell_xml,
    output: 'xdg-shell-private-code.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
executable('vkbasalt-hdr-client',
    'hdr_client.cpp', xdg_shell_header, xdg_shell_code, color_management_header, color_management_code,
    dependencies: [subproject('tinyexr').get_variable('tinyexr_dep'), dependency('vulkan'), dependency('wayland-client')],
    install: false)
endif
