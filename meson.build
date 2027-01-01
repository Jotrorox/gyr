# The build of gyr, its unit tests and tools/ (docs/fmt.md §10.3): meson
# and ninja, and beyond them nothing but a C11 compiler and libc.
#
#   meson setup build && meson compile -C build     build/gyr, -O2, asserts on
#   meson setup build-debug --buildtype=debug -Db_sanitize=address,undefined
#                                                   -O0 -g, ASan and UBSan, GYR_DEBUG
#   meson setup build-cov --buildtype=debug -Db_coverage=true -Ddebug_checks=disabled
#                                                   what test/coverage.sh measures
#   meson test -C build                             the whole suite (test/run.sh)
#   meson install -C build                          bin/gyr, share/gyr/std and lib
#
# Options (meson.options): decoder=c keeps the deferred log's decoder in C;
# debug_checks is GYR_DEBUG (the IR verifier after every stage), on by
# default in a debug build. test/meson.sh configures a build directory from
# the environment the test and bench scripts take (DEBUG=1, COVERAGE=1, CC,
# CFLAGS, GYR_C_DECODER=1).
#
# Two stages (docs/fmt.md §10.3): stage 0 is gyr built from C alone, with
# the log decoder of src/fmt.c. On a machine whose own host the AArch64
# backend builds for (macOS or Linux on AArch64), stage 0 then compiles
# std/fmt/decode, the same decoder written in Gyr, into a relocatable
# object for this machine (gyr build --lib --host, docs/export.md §10),
# and the final gyr links that object in place of the C decoder: gyr
# calls Gyr code from its own binary. Elsewhere (x86-64, -Ddecoder=c,
# a coverage build) stage 0 is the final gyr. Where there are two stages,
# stage 0 stays beside the final gyr as gyr-c, and test_fmt_c is the C
# decoder's unit test beside the Gyr decoder's test_fmt. `gyr --version`
# says which decoder is linked.
#
# NDEBUG is never defined: assert stays on in release builds, because a
# compiler that crashes loudly beats one that emits wrong bytes.

project('gyr', 'c',
  version : '0.0.0',
  license : 'MIT',
  meson_version : '>= 1.1',
  default_options : [
    'c_std=c11',
    'warning_level=3',   # -Wall -Wextra -Wpedantic
    'werror=true',
    'buildtype=release',
    'optimization=2',    # -O2, not release's -O3
    'b_ndebug=false',    # assert stays on in release builds
  ],
)

cc = meson.get_compiler('c')
src_root = meson.project_source_root()

add_project_arguments(cc.get_supported_arguments([
  '-Wshadow',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wformat=2',
  '-Wvla',
  '-Wno-unused-parameter',
]), language : 'c')

add_project_arguments('-DGYR_VERSION="@0@"'.format(meson.project_version()), language : 'c')

# MSVC on Windows: src/win32/ supplies the POSIX headers and functions the
# UCRT lacks, and msvc.h the GCC builtins (force-included). /W4 is kept
# but for the warnings gcc and clang have no counterpart of at -Wall
# -Wextra (implicit narrowing, unused parameters, constant conditions,
# standard C11 that MSVC calls an extension).
msvc = cc.get_argument_syntax() == 'msvc'
win32_src = []
if msvc
  add_project_arguments(
    '/utf-8',
    '/D_CRT_SECURE_NO_WARNINGS',
    '/D_CRT_NONSTDC_NO_WARNINGS',
    '/D_CRT_DECLARE_NONSTDC_NAMES=1',
    '/DWIN32_LEAN_AND_MEAN',
    '/DNOMINMAX',
    '/FI' + (src_root / 'src' / 'win32' / 'msvc.h'),
    '/wd4100', # unreferenced parameter (-Wno-unused-parameter)
    '/wd4127', # conditional expression is constant
    '/wd4146', # unary minus on an unsigned operand
    '/wd4200', # flexible array member
    '/wd4201', # anonymous struct or union
    '/wd4204', # non-constant aggregate initializer
    '/wd4221', # initializer takes the address of an automatic
    '/wd4244', # implicit narrowing conversion
    '/wd4267', # size_t to a smaller type
    '/wd4018', # signed/unsigned comparison (gcc's -Wsign-compare checks it)
    '/wd4132', # const object not initialized (zero-initialized static)
    '/wd4223', # non-lvalue array converted to a pointer (C11)
    '/wd4310', # cast truncates a constant
    '/wd4319', # ~ zero-extending to a wider type
    '/wd4324', # structure padded for an alignment specifier
    '/wd4334', # 32-bit shift converted to 64 bits
    '/wd4389', # signed/unsigned == (gcc's -Wsign-compare checks it)
    '/wd4090', # different const qualifiers (qsort over pointers to const)
    '/wd4701', # potentially uninitialized local
    '/wd4702', # unreachable code (found by the optimizer)
    '/wd4703', # potentially uninitialized pointer
    '/wd4706', # assignment within a conditional
    language : 'c')
  # Files open in binary mode unless "t" asks for text: gyr writes images,
  # and its text dumps end lines with \n everywhere.
  add_project_link_arguments('binmode.obj', 'ws2_32.lib', 'dbghelp.lib', language : 'c')
  win32_src = files('src/win32/posix.c')
endif

debug_checks = get_option('debug_checks')
if debug_checks.enabled() or (debug_checks.auto() and get_option('debug') and get_option('optimization') == '0')
  add_project_arguments('-DGYR_DEBUG=1', '-fno-omit-frame-pointer', language : 'c')
endif

# The git revision, regenerated on every build (not only at configure time).
rev_h = vcs_tag(
  command : ['git', 'describe', '--always', '--dirty', '--abbrev=12'],
  fallback : 'unknown',
  input : 'src/rev.h.in',
  output : 'rev.h',
  replace_string : '@GYR_REV@',
)

inc = msvc ? include_directories('src', 'src/win32') : include_directories('src')

# Every src/*.c but main.c and fmt.c, which is built twice: with its C
# decoder for stage 0 and as the bridge to the Gyr decoder for the final gyr.
core_src = files(
  'src/a64.c',
  'src/a64_enc.c',
  'src/a64_lib.c',
  'src/a64_out.c',
  'src/a64_prof.c',
  'src/a64_ra.c',
  'src/a64_rt.c',
  'src/a64_sel.c',
  'src/a64_simd.c',
  'src/accel.c',
  'src/affine.c',
  'src/arena.c',
  'src/async.c',
  'src/avr.c',
  'src/avr_out.c',
  'src/avr_ra.c',
  'src/avr_rt.c',
  'src/bindgen.c',
  'src/blobs.c',
  'src/cabi.c',
  'src/cache.c',
  'src/calls.c',
  'src/values.c',
  'src/reflect.c',
  'src/check.c',
  'src/comptime.c',
  'src/comptime_io.c',
  'src/contract.c',
  'src/cores.c',
  'src/cparse.c',
  'src/cparse_cmd.c',
  'src/cparse_dump.c',
  'src/cparse_hdrs.c',
  'src/cpp.c',
  'src/crypto.c',
  'src/dap.c',
  'src/dap_gdb.c',
  'src/debug.c',
  'src/deps.c',
  'src/diag.c',
  'src/doc.c',
  'src/library.c',
  'src/driver.c',
  'src/desktop.c',
  'src/dwarf.c',
  'src/dwarf64.c',
  'src/dwarf64_read.c',
  'src/elf.c',
  'src/elf64.c',
  'src/elf64_obj.c',
  'src/elf_obj.c',
  'src/elf_read.c',
  'src/esp_cmd.c',
  'src/esp_image.c',
  'src/esp_secure.c',
  'src/events.c',
  'src/export.c',
  'src/flash.c',
  'src/flash_cdc.c',
  'src/flash_dap.c',
  'src/flash_esp.c',
  'src/flash_stk500.c',
  'src/flash_uf2.c',
  'src/fuse.c',
  'src/gdbstub.c',
  'src/guard.c',
  'src/host.c',
  'src/host_dbg.c',
  'src/inline.c',
  'src/intern.c',
  'src/android.c',
  'src/android_device.c',
  'src/ios.c',
  'src/mobile.c',
  'src/ir.c',
  'src/ir_lower.c',
  'src/json.c',
  'src/lex.c',
  'src/link.c',
  'src/link_cmd.c',
  'src/link_dump.c',
  'src/link_reloc.c',
  'src/loaded.c',
  'src/lsp.c',
  'src/macho.c',
  'src/manifest.c',
  'src/md5.c',
  'src/modreq.c',
  'src/module.c',
  'src/opt.c',
  'src/opt_alias.c',
  'src/opt_speed.c',
  'src/parse.c',
  'src/pe.c',
  'src/power.c',
  'src/print.c',
  'src/prof.c',
  'src/prof_gpu.c',
  'src/program.c',
  'src/resolve.c',
  'src/roots.c',
  'src/rsa.c',
  'src/rv32.c',
  'src/rv32_lib.c',
  'src/rv32_out.c',
  'src/rv32_ra.c',
  'src/rv32_rt.c',
  'src/rv32_sel.c',
  'src/sha256.c',
  'src/shader.c',
  'src/sign.c',
  'src/sim_accel.c',
  'src/sim_avr.c',
  'src/sim_cm.c',
  'src/sim_cm_dec.c',
  'src/sim_cm_fp.c',
  'src/sim_cm_i2c.c',
  'src/sim_i2c_master.c',
  'src/sim_cm_io.c',
  'src/sim_cm_mpu.c',
  'src/sim_cm_prof.c',
  'src/sim_cm_testio.c',
  'src/sim_cm_v8.c',
  'src/sim_common.c',
  'src/sim_dma.c',
  'src/sim_esp.c',
  'src/sim_esp_accel.c',
  'src/sim_esp_lp.c',
  'src/sim_i2c.c',
  'src/sim_net.c',
  'src/sim_pio.c',
  'src/sim_rom.c',
  'src/sim_nrf.c',
  'src/sim_rp2.c',
  'src/sim_rv32.c',
  'src/sim_rv32_dec.c',
  'src/sim_rv32_irq.c',
  'src/sim_rv32_pmp.c',
  'src/simd.c',
  'src/stack.c',
  'src/stacks.c',
  'src/threads.c',
  'src/thumb.c',
  'src/thumb_lib.c',
  'src/thumb_out.c',
  'src/thumb_peep.c',
  'src/thumb_ra.c',
  'src/thumb_rt.c',
  'src/thumb_sel.c',
  'src/types.c',
  'src/uf2.c',
  'src/vectorize.c',
  'src/wasm.c',
  'src/wasm_cfg.c',
  'src/wasm_num.c',
  'src/wasm_opt.c',
  'src/wasm_out.c',
  'src/wasm_rt.c',
  'src/wasm_sel.c',
  'src/wasm_simd.c',
  'src/wasm_stack.c',
  'src/x64.c',
  'src/x64_enc.c',
  'src/x64_out.c',
  'src/x64_prof.c',
  'src/x64_ra.c',
  'src/x64_rt.c',
  'src/x64_sel.c',
  'src/x64_simd.c',
  'src/x64_threads.c',
  'src/x64_win.c',
)

core_lib = static_library('gyr_core', core_src, win32_src,
  include_directories : inc,
  build_by_default : false,
)
core_o = core_lib.extract_all_objects(recursive : false)

fmt_c_lib = static_library('gyr_fmt_c', 'src/fmt.c',
  include_directories : inc,
  build_by_default : false,
)
fmt_c_o = fmt_c_lib.extract_all_objects(recursive : false)

# The host the AArch64 backend builds the decoder for: this machine's.
decoder_host = ''
if host_machine.cpu_family() == 'aarch64' and meson.can_run_host_binaries()
  if host_machine.system() == 'darwin'
    decoder_host = 'macos-aarch64'
  elif host_machine.system() == 'linux'
    decoder_host = 'linux-aarch64'
  endif
endif
if get_option('decoder') == 'c' or get_option('b_coverage')
  decoder_host = ''
endif

# Stage 0: the C decoder.
stage0 = executable(decoder_host != '' ? 'gyr-c' : 'gyr',
  'src/main.c', rev_h,
  include_directories : inc,
  objects : [core_o, fmt_c_o],
  install : decoder_host == '',
)

if decoder_host != ''
  # Stage 1: std/fmt/decode by stage 0, linked in place of the C decoder.
  # It depends on stage 0 (the compiler) and on std/, whose files are listed
  # at configure time: a new file of std/ only matters once an old one uses it.
  sh = find_program('sh')
  std_files = run_command('find', src_root / 'std', '-type', 'f',
    '(', '-name', '*.gyr', '-o', '-name', '*.toml', ')',
    check : true).stdout().strip().split('\n')
  decode = custom_target('decode',
    input : 'std/fmt/decode/decode.gyr',
    output : ['decode.o', 'decode.h'],
    command : [sh, '-c',
      '"$1" build --lib --host "$2" --std "$3" "$4" -o "$5" >"$5.txt" 2>&1 || ' +
      '{ cat "$5.txt" >&2; echo "meson.build: stage 0 could not build std/fmt/decode (-Ddecoder=c keeps the C decoder)" >&2; exit 1; }',
      'sh', stage0, decoder_host, src_root / 'std', '@INPUT@', '@OUTPUT0@'],
    depend_files : std_files,
  )
  fmt_gyr_lib = static_library('gyr_fmt_gyr', 'src/fmt.c', decode[1],
    include_directories : inc,
    c_args : ['-DGYR_DECODER', '-DGYR_DECODER_HOST="@0@"'.format(decoder_host)],
    build_by_default : false,
  )
  gyr_o = [core_o, fmt_gyr_lib.extract_all_objects(recursive : false)]
  gyr_src = [decode[0]]
  gyr = executable('gyr', 'src/main.c', rev_h, gyr_src,
    include_directories : inc,
    objects : gyr_o,
    install : true,
  )
else
  gyr_o = [core_o, fmt_c_o]
  gyr_src = []
  gyr = stage0
endif

# The unit tests, test/unit/test_*.c, each linked from the final gyr's
# objects but main.c; test/run.sh runs them with their arguments. A new
# one goes in this list and in test/run.sh.
unit_tests = [
  'a64_enc',
  'a64_forms',
  'arena',
  'cache',
  'comptime',
  'cparse',
  'dap',
  'dwarf',
  'dwarf64',
  'elf64',
  'elf_obj',
  'esp',
  'esp_secure',
  'flash',
  'fmt',
  'fuse',
  'guard',
  'intern',
  'ir',
  'lex',
  'macho',
  'manifest',
  'opt',
  'parse',
  'path',
  'pe',
  'resolve',
  'rsa',
  'rsp',
  'rv32',
  'sha256',
  'sign',
  'sim',
  'sim_cm',
  'sim_net',
  'sim_pio',
  'sim_rv32',
  'types',
  'uf2',
  'x64_enc',
]
unit_inc = [inc, include_directories('test/unit')]
# Their fakes are POSIX's: pseudo-terminals, fork, sockets (src/win32/
# has none of them).
if msvc
  unit_tests_posix = ['dap', 'esp', 'flash', 'rsp', 'sim_net']
  unit_tests_win = []
  foreach t : unit_tests
    if t not in unit_tests_posix
      unit_tests_win += t
    endif
  endforeach
  unit_tests = unit_tests_win
endif
foreach t : unit_tests
  executable('test_' + t, 'test/unit/test_' + t + '.c', gyr_src,
    include_directories : unit_inc,
    objects : gyr_o,
  )
endforeach
# the C decoder's unit test beside the Gyr decoder's
if decoder_host != ''
  executable('test_fmt_c', 'test/unit/test_fmt.c',
    include_directories : unit_inc,
    objects : [core_o, fmt_c_o],
  )
endif

# meson install: bin/gyr, and std/ and lib/ as share/gyr/std and
# share/gyr/lib, where gyr looks for them beside an installed binary
# (default_std in src/driver.c; lib = "NAME" in [deps]). A script copies
# them so that only the files git tracks go (no .gyr/ caches, no built
# examples; tools/install_tree.sh). meson uninstall leaves them.
meson.add_install_script(find_program('sh'),
  meson.current_source_dir() / 'tools' / 'install_tree.sh',
  get_option('datadir') / 'gyr', 'std', 'lib',
  dry_run : true,
)

# tools/ (docs/manifest.md §16.4, docs/host.md §4, docs/fmt.md §11):
# standalone C11 programs, one per tools/*.c.
foreach t : ['pow5_tables', 'ryu_tables', 'svd2gyr', 'syscall2gyr']
  executable(t, 'tools/' + t + '.c', win32_src, include_directories : msvc ? inc : [])
endforeach

json_pack = executable('gyr-json-pack', 'tools/json-pack.c',
  objects : core_lib.extract_objects('src/arena.c', 'src/json.c', win32_src),
  include_directories : inc,
  install : true,
)
install_data('tools/desktop-release.sh', install_dir : get_option('bindir'),
  rename : 'gyr-desktop-release', install_mode : 'rwxr-xr-x')
install_data('tools/json-build.sh', install_dir : get_option('bindir'),
  rename : 'gyr-json-build', install_mode : 'rwxr-xr-x')

# The whole suite on this build directory (test/run.sh; GYR_BUILT: meson
# has built it).
test('suite', find_program('sh'),
  args : [src_root / 'test/run.sh'],
  env : {'OUT' : meson.current_build_dir(), 'GYR_BUILT' : '1'},
  depends : [gyr, json_pack],
  timeout : 0,
  verbose : true,
)
