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
  'src/events.c',
  'src/avr.c',
  'src/avr_out.c',
  'src/avr_ra.c',
  'src/avr_rt.c',
  'src/bindgen.c',
  'src/blobs.c',
  'src/cabi.c',
  'src/calls.c',
  'src/cores.c',
  'src/power.c',
  'src/loaded.c',
  'src/check.c',
  'src/comptime.c',
  'src/comptime_io.c',
  'src/contract.c',
  'src/crypto.c',
  'src/cparse.c',
  'src/cparse_cmd.c',
  'src/cparse_dump.c',
  'src/cparse_hdrs.c',
  'src/cpp.c',
  'src/dap.c',
  'src/dap_gdb.c',
  'src/debug.c',
  'src/deps.c',
  'src/diag.c',
  'src/driver.c',
  'src/dwarf.c',
  'src/elf.c',
  'src/elf_read.c',
  'src/elf_obj.c',
  'src/export.c',
  'src/flash.c',
  'src/flash_cdc.c',
  'src/flash_dap.c',
  'src/flash_esp.c',
  'src/link.c',
  'src/link_cmd.c',
  'src/link_dump.c',
  'src/link_reloc.c',
  'src/esp_cmd.c',
  'src/esp_image.c',
  'src/esp_secure.c',
  'src/md5.c',
  'src/flash_stk500.c',
  'src/flash_uf2.c',
  'src/fmt.c',
  'src/fuse.c',
  'src/gdbstub.c',
  'src/guard.c',
  'src/host.c',
  'src/inline.c',
  'src/intern.c',
  'src/ir.c',
  'src/ir_lower.c',
  'src/json.c',
  'src/lex.c',
  'src/lsp.c',
  'src/manifest.c',
  'src/modreq.c',
  'src/module.c',
  'src/opt.c',
  'src/parse.c',
  'src/print.c',
  'src/program.c',
  'src/shader.c',
  'src/resolve.c',
  'src/roots.c',
  'src/rsa.c',
  'src/sha256.c',
  'src/simd.c',
  'src/vectorize.c',
  'src/sim_avr.c',
  'src/sim_cm.c',
  'src/sim_cm_dec.c',
  'src/sim_cm_io.c',
  'src/sim_cm_prof.c',
  'src/sim_cm_testio.c',
  'src/sim_cm_v8.c',
  'src/sim_cm_fp.c',
  'src/sim_cm_mpu.c',
  'src/sim_rv32.c',
  'src/sim_rv32_dec.c',
  'src/sim_rv32_irq.c',
  'src/sim_esp.c',
  'src/sim_esp_lp.c',
  'src/sim_rom.c',
  'src/sim_net.c',
  'src/sim_cm_i2c.c',
  'src/sim_rv32_pmp.c',
  'src/sim_dma.c',
  'src/sim_accel.c',
  'src/sim_esp_accel.c',
  'src/sim_pio.c',
  'src/sim_rp2.c',
  'src/sim_common.c',
  'src/sim_i2c.c',
  'src/stack.c',
  'src/stacks.c',
  'src/threads.c',
  'src/thumb.c',
  'src/thumb_out.c',
  'src/thumb_peep.c',
  'src/thumb_ra.c',
  'src/thumb_rt.c',
  'src/thumb_lib.c',
  'src/thumb_sel.c',
  'src/types.c',
  'src/uf2.c',
)

inc = include_directories('src')

motelib = static_library('mote', lib_src, include_directories : inc)

mote = executable('mote', 'src/main.c', rev_h,
  include_directories : inc,
  link_with : motelib,
)

# Unit tests: one executable per file in test/unit/.
foreach t : ['arena', 'intern', 'types', 'flash', 'fmt', 'dwarf']
  exe = executable('test_' + t, 'test/unit/test_' + t + '.c',
    include_directories : inc,
    link_with : motelib,
  )
  test(t, exe, suite : 'unit')
endforeach

# SHA-256 and RSA (docs/crypto.md §9).
test_sha256 = executable('test_sha256', 'test/unit/test_sha256.c',
  include_directories : inc,
  link_with : motelib,
)
test('sha256', test_sha256, suite : 'unit')
test_rsa = executable('test_rsa', 'test/unit/test_rsa.c',
  include_directories : inc,
  link_with : motelib,
)
test('rsa', test_rsa,
  args : [meson.project_source_root() / 'test/crypto/pss.txt',
          meson.project_source_root() / 'test/crypto/test3072.pem',
          meson.project_source_root() / 'test/crypto/test3072.pk8.pem',
          meson.project_source_root() / 'test/crypto/test3072.pub.pem'],
  suite : 'unit',
)

# test_rsp: the scripted gdb client test/debug.sh runs against mote sim --gdb.
test_rsp = executable('test_rsp', 'test/unit/test_rsp.c',
  include_directories : inc,
  link_with : motelib,
)

test_uf2 = executable('test_uf2', 'test/unit/test_uf2.c',
  include_directories : inc,
  link_with : motelib,
)
test('uf2', test_uf2,
  args : [mote.full_path(), meson.project_source_root() / 'test/thumb/blink/blink.mt'],
  depends : mote,
  suite : 'unit',
)

# test_dap: CMSIS-DAP against the fake probe and part (docs/flash.md §10.9).
test_dap = executable('test_dap', 'test/unit/test_dap.c',
  include_directories : inc,
  link_with : motelib,
)
test('dap', test_dap,
  args : [meson.project_source_root() / 'std'],
  suite : 'unit',
)

# test_esp: the ESP32 image, partition table, MD5, SLIP and the fake ROM
# loader test/esp.sh serves (docs/esp.md §10).
test_esp = executable('test_esp', 'test/unit/test_esp.c',
  include_directories : inc,
  link_with : motelib,
)
test('esp', test_esp,
  args : [meson.project_source_root()],
  suite : 'unit',
)

# test_fuse: mote fuse's decoder, dumps and dry-run checks (docs/esp.md §14.7).
test_fuse = executable('test_fuse', 'test/unit/test_fuse.c',
  include_directories : inc,
  link_with : motelib,
)
test('fuse', test_fuse,
  args : [meson.project_source_root() / 'std'],
  suite : 'unit',
)

# test_esp_secure: Secure Boot V2's signature sector on ESP images
# (docs/esp.md §13.9).
test_esp_secure = executable('test_esp_secure', 'test/unit/test_esp_secure.c',
  include_directories : inc,
  link_with : motelib,
)
test('esp_secure', test_esp_secure,
  args : [meson.project_source_root()],
  suite : 'unit',
)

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

test_sim_cm = executable('test_sim_cm', 'test/unit/test_sim_cm.c',
  include_directories : inc,
  link_with : motelib,
)
test('sim_cm', test_sim_cm,
  args : [meson.project_source_root() / 'test/sim/cm/isa.txt'],
  suite : 'unit',
)

test_sim_rv32 = executable('test_sim_rv32', 'test/unit/test_sim_rv32.c',
  include_directories : inc,
  link_with : motelib,
)
test('sim_rv32', test_sim_rv32,
  args : [meson.project_source_root() / 'test/sim/rv32/isa.txt'],
  suite : 'unit',
)

test_sim_pio = executable('test_sim_pio', 'test/unit/test_sim_pio.c',
  include_directories : inc,
  link_with : motelib,
)
test('sim_pio', test_sim_pio,
  args : [meson.project_source_root() / 'test/sim/pio/pio.txt'],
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

# The bundled C parser (docs/cparse.md §9): its interface, its golden
# headers and the vendor headers.
test_cparse = executable('test_cparse', 'test/unit/test_cparse.c',
  include_directories : inc,
  link_with : motelib,
)
test('cparse_unit', test_cparse,
  args : [meson.project_source_root() / 'test/cparse'],
  suite : 'unit',
)
test('link', find_program('sh'),
  args : [meson.project_source_root() / 'test/link/run.sh', mote.full_path(),
          meson.project_source_root()],
  depends : mote,
  suite : 'golden',
)
test('cparse', find_program('sh'),
  args : [meson.project_source_root() / 'test/cparse/run.sh', mote.full_path(),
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
