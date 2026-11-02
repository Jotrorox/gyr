project('mote', 'c',
  version : '0.0.0',
  license : 'MIT',
  meson_version : '>= 1.1',
  default_options : [
    'c_std=c11',
    'warning_level=3',   # -Wall -Wextra -Wpedantic
    'werror=true',
    'buildtype=release',
    'b_ndebug=if-release',
  ],
)

cc = meson.get_compiler('c')

add_project_arguments(cc.get_supported_arguments([
  '-Wshadow',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wformat=2',
  '-Wvla',
  '-Wno-unused-parameter',
]), language : 'c')

add_project_arguments('-DMOTE_VERSION="@0@"'.format(meson.project_version()), language : 'c')

if get_option('debug')
  add_project_arguments('-DMOTE_DEBUG=1', language : 'c')
endif

# Git revision, regenerated on every build (not only at configure time).
rev_h = vcs_tag(
  command : ['git', 'describe', '--always', '--dirty', '--abbrev=12'],
  fallback : 'unknown',
  input : 'src/rev.h.in',
  output : 'rev.h',
  replace_string : '@MOTE_REV@',
)

lib_src = files(
  'src/arena.c',
  'src/diag.c',
  'src/driver.c',
  'src/intern.c',
  'src/lex.c',
)

inc = include_directories('src')

motelib = static_library('mote', lib_src, include_directories : inc)

mote = executable('mote', 'src/main.c', rev_h,
  include_directories : inc,
  link_with : motelib,
)

# Unit tests: one executable per file in test/unit/.
foreach t : ['arena', 'intern']
  exe = executable('test_' + t, 'test/unit/test_' + t + '.c',
    include_directories : inc,
    link_with : motelib,
  )
  test(t, exe, suite : 'unit')
endforeach

# Golden tests.
golden = executable('golden', 'test/golden.c')
test('golden', golden,
  args : ['--mote', mote.full_path(), '--root', meson.project_source_root()],
  depends : mote,
  suite : 'golden',
)
