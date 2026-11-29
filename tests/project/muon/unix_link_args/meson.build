# SPDX-FileCopyrightText: Stone Tickle <lattis@mochiro.moe>
# SPDX-License-Identifier: GPL-3.0-only

project('unix_link_args', 'c')

cc = meson.get_compiler('c')

if cc.get_argument_syntax() != 'msvc'
    error('MESON_SKIP_TEST: test requires an msvc-style linker')
endif

shlwapi_src = files('shlwapi.c')

assert(cc.links(shlwapi_src, args: ['-lshlwapi']), '-lshlwapi failed in cc.links')

# Unix-style link_args coming from a dependency (as pkg-config would provide
# them) are converted by the linker's to_native handler: -lshlwapi -> shlwapi.lib.
executable(
    'dep_link_args',
    shlwapi_src,
    dependencies: declare_dependency(link_args: ['-lshlwapi']),
)

# -L and -l pointing at a library built by this project:
# -L<dir> -> /LIBPATH:<dir> and -lfoo -> foo.lib.
foo = static_library('foo', 'foo.c', name_prefix: '', name_suffix: 'lib')
executable(
    'local_lib',
    'main.c',
    link_args: ['-L' + meson.current_build_dir(), '-lfoo'],
    link_depends: foo,
)
