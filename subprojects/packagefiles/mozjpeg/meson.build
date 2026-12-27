project('mozjpeg', 'c', version: '4.1.5', default_options: ['c_std=gnu11'])

# The encoder, and the decoder for libultrahdr. Without the SIMD code, which needs NASM: the files are the same, and most of the time goes into the trellis
# search, which has none. A 4K picture takes 20 to 31 % more instructions this way.
cc = meson.get_compiler('c')
size_of_size_t = cc.sizeof('size_t')

jconfig = configuration_data({
    'JPEG_LIB_VERSION': 62,
    'VERSION': meson.project_version(),
    'LIBJPEG_TURBO_VERSION_NUMBER': 4001005,
    'BITS_IN_JSAMPLE': 8,
    'MEM_SRCDST_SUPPORTED': true,
})
configure_file(input: 'jconfig.h.in', output: 'jconfig.h', format: 'cmake', configuration: jconfig)

jconfigint = configuration_data({
    'BUILD': 'vkBasalt-reloaded',
    'INLINE': 'inline __attribute__((always_inline))',
    'THREAD_LOCAL': '__thread',
    'CMAKE_PROJECT_NAME': 'mozjpeg',
    'VERSION': meson.project_version(),
    'SIZE_T': size_of_size_t,
    'HAVE_BUILTIN_CTZL': cc.has_function('__builtin_ctzl') and cc.sizeof('unsigned long') == size_of_size_t,
})
configure_file(input: 'jconfigint.h.in', output: 'jconfigint.h', format: 'cmake', configuration: jconfigint)
configure_file(input: 'jversion.h.in', output: 'jversion.h', format: 'cmake',
    configuration: {'COPYRIGHT_YEAR': '1991-2023'})

mozjpeg_inc = include_directories('.')

mozjpeg_lib = static_library('mozjpeg',
    'jcapimin.c',
    'jcapistd.c',
    'jccoefct.c',
    'jccolor.c',
    'jcdctmgr.c',
    'jcext.c',
    'jchuff.c',
    'jcicc.c',
    'jcinit.c',
    'jcmainct.c',
    'jcmarker.c',
    'jcmaster.c',
    'jcomapi.c',
    'jcparam.c',
    'jcphuff.c',
    'jcprepct.c',
    'jcsample.c',
    'jdapimin.c',
    'jdapistd.c',
    'jdatadst.c',
    'jdatasrc.c',
    'jdcoefct.c',
    'jdcolor.c',
    'jddctmgr.c',
    'jdhuff.c',
    'jdicc.c',
    'jdinput.c',
    'jdmainct.c',
    'jdmarker.c',
    'jdmaster.c',
    'jdmerge.c',
    'jdphuff.c',
    'jdpostct.c',
    'jdsample.c',
    'jerror.c',
    'jfdctflt.c',
    'jfdctfst.c',
    'jfdctint.c',
    'jidctflt.c',
    'jidctfst.c',
    'jidctint.c',
    'jidctred.c',
    'jmemmgr.c',
    'jmemnobs.c',
    'jquant1.c',
    'jquant2.c',
    'jsimd_none.c',
    'jutils.c',
    include_directories: mozjpeg_inc,
    # Counts bits with an instruction in place of a 64 KB table. jcdctmgr.c still has its own copy of the table
    c_args: ['-DUSE_CLZ_INTRINSIC'],
    # Games bring their own libjpeg, whose functions have the same names
    gnu_symbol_visibility: 'hidden',
    pic: true,
    override_options: ['b_lto=false', 'optimization=2', 'warning_level=0'],
)

mozjpeg_dep = declare_dependency(
    link_with: mozjpeg_lib,
    include_directories: mozjpeg_inc,
)
