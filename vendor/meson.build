# OUT must be this dir: custom_target outputs can't live in a subdirectory.
# Always build=release - a debug mupdf is far too slow on the Kindle.
# HAVE_OBJCOPY=no: otherwise fonts are embedded with the host `ld`, giving x86 objects in arm builds.
# mupdf's make doesn't track flag changes - after editing these, rm -rf build*/vendor.
mupdf_src = meson.current_source_dir() / 'mupdf'
cc = meson.get_compiler('c')
nproc = run_command('nproc', check: false).stdout().strip()

mupdf_libs = custom_target('mupdf',
    output: ['libmupdf.a', 'libmupdf-third.a'],
    depend_files: files('mupdf/include/mupdf/fitz/version.h', 'compat/getentropy.h'),
    console: true,
    command: [
        find_program('make'), '-C', mupdf_src, '-j' + (nproc != '' ? nproc : '1'),
        'OUT=' + meson.current_build_dir(),
        'CC=' + ' '.join(cc.cmd_array()),
        'CXX=' + ' '.join(meson.get_compiler('cpp').cmd_array()),
        'AR=' + find_program('ar').full_path(),
        'OS=Linux', 'build=release', 'verbose=no',
        'USE_SYSTEM_LIBS=no', 'HAVE_X11=no', 'HAVE_GLUT=no', 'HAVE_CURL=no',
        'HAVE_TESSERACT=no', 'HAVE_LEPTONICA=no', 'barcode=no', 'brotli=no',
        'HAVE_OBJCOPY=no',
        'XCFLAGS=-DTOFU_CJK -DTOFU_NOTO -DTOFU_SIL -DNO_ICC -ffunction-sections -fdata-sections'
            + ' -include ' + meson.current_source_dir() / 'compat/getentropy.h',
        'libs',
    ],
)

mupdf_dep = declare_dependency(
    sources: files('compat/getentropy.c'),
    link_with: [mupdf_libs[0], mupdf_libs[1]],
    include_directories: include_directories('mupdf/include', is_system: true),
    dependencies: cc.find_library('m'),
)
