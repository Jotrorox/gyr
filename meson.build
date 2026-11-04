project('mote', 'c',
  version : '0.0.0',
  license : 'MIT',
  meson_version : '>= 1.1',
  default_options : [
    'c_std=c11',
    'warning_level=3',   # -Wall -Wextra -Wpedantic
    'werror=true',
    'buildtype=release',
    'b_ndebug=false',    # assert stays on in release builds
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
  'src/affine.c',
  'src/arena.c',
  'src/async.c',
  'src/avr.c',
  'src/avr_out.c',
  'src/avr_ra.c',
  'src/avr_rt.c',
  'src/calls.c',
  'src/check.c',
  'src/comptime.c',
  'src/comptime_io.c',
  'src/diag.c',
  'src/driver.c',
  'src/inline.c',
  'src/intern.c',
  'src/ir.c',
  'src/ir_lower.c',
  'src/lex.c',
  'src/manifest.c',
  'src/module.c',
  'src/opt.c',
  'src/parse.c',
  'src/print.c',
  'src/resolve.c',
  'src/roots.c',
  'src/sim_avr.c',
  'src/stack.c',
  'src/types.c',
)

inc = include_directories('src')

motelib = static_library('mote', lib_src, include_directories : inc)

mote = executable('mote', 'src/main.c', rev_h,
  include_directories : inc,
  link_with : motelib,
)

# Unit tests: one executable per file in test/unit/.
foreach t : ['arena', 'intern', 'types']
  exe = executable('test_' + t, 'test/unit/test_' + t + '.c',
    include_directories : inc,
    link_with : motelib,
  )
  test(t, exe, suite : 'unit')
endforeach

test_lex = executable('test_lex', 'test/unit/test_lex.c',
  include_directories : inc,
  link_with : motelib,
)
test('lex', test_lex,
  args : [meson.project_source_root() / 'test/lex/tokens.mt'],
  suite : 'unit',
)

test_parse = executable('test_parse', 'test/unit/test_parse.c',
  include_directories : inc,
  link_with : motelib,
)
test('parse', test_parse,
  args : [meson.project_source_root() / 'test'],
  suite : 'unit',
)

test_resolve = executable('test_resolve', 'test/unit/test_resolve.c',
  include_directories : inc,
  link_with : motelib,
)
test('resolve', test_resolve,
  args : [meson.project_source_root() / 'test/resolve'],
  suite : 'unit',
)

test_comptime = executable('test_comptime', 'test/unit/test_comptime.c',
  include_directories : inc,
  link_with : motelib,
)
test('comptime', test_comptime,
  args : [meson.project_source_root() / 'test/comptime', meson.project_source_root() / 'std'],
  suite : 'unit',
)

test_manifest = executable('test_manifest', 'test/unit/test_manifest.c',
  include_directories : inc,
  link_with : motelib,
)
test('manifest', test_manifest,
  args : [meson.project_source_root() / 'test/manifest', meson.project_source_root() / 'std'],
  suite : 'unit',
)

test_ir = executable('test_ir', 'test/unit/test_ir.c',
  include_directories : inc,
  link_with : motelib,
)
test('ir', test_ir,
  args : [meson.project_source_root() / 'test/ir'],
  suite : 'unit',
)

test_opt = executable('test_opt', 'test/unit/test_opt.c',
  include_directories : inc,
  link_with : motelib,
)
test('opt', test_opt,
  args : [meson.project_source_root() / 'test/opt'],
  suite : 'unit',
)

test_sim = executable('test_sim', 'test/unit/test_sim.c',
  include_directories : inc,
  link_with : motelib,
)
test('sim', test_sim,
  args : [meson.project_source_root() / 'test/sim/isa.txt'],
  suite : 'unit',
)

test('ir_corpus', find_program('sh'),
  args : [meson.project_source_root() / 'test/ir_corpus.sh', mote.full_path(),
          meson.project_source_root()],
  depends : mote,
  suite : 'golden',
)

# Two builds of an unchanged tree: identical output and mote.lock.
test('comptime_repro', find_program('sh'),
  args : [meson.project_source_root() / 'test/comptime_repro.sh', mote.full_path(),
          meson.project_source_root()],
  depends : mote,
  suite : 'golden',
)

# Golden tests.
test('golden', find_program('sh'),
  args : [meson.project_source_root() / 'test/golden.sh', '--mote', mote.full_path(),
          '--root', meson.project_source_root()],
  depends : mote,
  suite : 'golden',
  timeout : 300,
)
