data_dir = get_option('datadir')

vulkan_layer_dir = get_option('manifest_dir')
if vulkan_layer_dir == ''
    vulkan_layer_dir = join_paths(data_dir, 'vulkan', 'implicit_layer.d')
endif

configure_file(
    input : 'VkLayer_Basalt_reloaded.json.in',
    output : 'VkLayer_Basalt_reloaded.json',
    configuration : {'ld_lib_dir_vkbasalt' : ld_lib_dir_vkbasalt},
    install : true,
    install_dir : vulkan_layer_dir,
)
