#!/bin/sh
# Exercise the compiler and its ABI independently of the lib/wasm fixtures.
# The built-in tests use the Gyr VM. Validate a second time with external
# engines when available, keeping the compiler build free of SDK dependencies.
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
src=$root/test/wasm_backend
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-wasm-backend.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
. "$root/test/timeout.sh"

compile() {
    image=$1
    shift
    "$gyr" build --verify --target wasm32 -o "$tmp/$image.wasm" "$@"
}

compile add --lib --release "$src/add.gyr"
# A library has no WASI command whose exit could report a failed check.
# The pure module, including its checked addition, needs no imports.
"$gyr" build --host wasm32-wasi --lib --release --verify "$src/add.gyr" -o "$tmp/add_lib.wasm"
"$gyr" build --host wasm32-wasi --release --verify "$src/add.gyr" -o "$tmp/add_auto.wasm"
cmp "$tmp/add.wasm" "$tmp/add_lib.wasm"
cmp "$tmp/add.wasm" "$tmp/add_auto.wasm"
compile select --lib --release --asm "$src/select.gyr" >"$tmp/select.wat"
grep -Fq 'if (result i32)' "$tmp/select.wat"
grep -Fq 'if (result f64)' "$tmp/select.wat"
compile bits --lib --release --asm "$root/test/ir/wasm_bits.gyr" >"$tmp/bits.wat"
compile bits_debug --lib -O0 "$root/test/ir/wasm_bits.gyr"
compile match --lib --release --asm "$src/match.gyr" >"$tmp/match.wat"
compile match_size --lib -Os "$src/match.gyr"
compile match_debug --lib -O0 "$src/match.gyr"
grep -q 'br_table 0 2 1 6 4 5 3 6' "$tmp/match.wat"
for op in i32.clz i32.ctz i32.popcnt i64.clz i64.ctz i64.popcnt i32.rotl i64.rotr; do
    grep -Fq "$op" "$tmp/bits.wat"
done
compile entry --release --asm "$src/entry.gyr" >"$tmp/entry.wat"
compile boundary --release "$src/boundary.gyr"
compile frames --release --asm "$src/frames.gyr" >"$tmp/frames.wat"
compile frames_checked --release --check-roots --asm "$src/frames.gyr" >"$tmp/checked.wat"
compile frames_debug -O0 "$src/frames.gyr"
compile recurse --release "$src/recurse.gyr"
if grep -q 'global.set' "$tmp/frames.wat"; then exit 1; fi
grep -q 'global.set' "$tmp/checked.wat"
if "$gyr" timing --host wasm32 "$src/frames.gyr" >"$tmp/out" 2>"$tmp/err"; then exit 1; fi
grep -q 'WebAssembly instruction times depend on the engine' "$tmp/err"
"$gyr" build --host wasm32-wasi --release --verify "$src/frames.gyr" -o "$tmp/frames_wasi.wasm"
compile roots --release --check-roots "$root/test/ir/host_roots.gyr"
compile signed_join -Os "$root/test/ir/signed_join.gyr"
compile old_length --release "$src/old_length.gyr"
# Count the matching kernel's opcodes in WAT, including the implicit
# function end, independently of the size report. Skip local declarations.
shader=$root/test/shader/size/particles_a64.gyr
compile particles --asm "$shader" >"$tmp/particles.wat"
"$gyr" size --host wasm32 --verify --shader particles "$shader" >"$tmp/particles.size"
ops=$(awk '/;; particles__run_step$/ { body = 1; next }
    body && !/\(local / { n++ }
    body && /^  \)$/ { print n; exit }' "$tmp/particles.wat")
test "$ops" -gt 0
test "$(awk '$1 == "step" { print $3 }' "$tmp/particles.size")" = "$ops"
compile choose --release "$root/test/roots/ok_escape_outer.gyr"
compile import -Os "$src/import.gyr"
compile external --import-memory --initial-pages 2 --max-pages 3 -Os --asm "$src/import.gyr" >"$tmp/external.wat"
compile imported_data --import-memory -Os "$src/data.gyr"
compile pages --initial-pages 2 --max-pages 3 --asm "$src/pages.gyr" >"$tmp/pages.wat"
grep -Fq '(import "env" "memory" (memory 2 3))' "$tmp/external.wat"
"$gyr" size --host wasm32 --import-memory --initial-pages 2 --max-pages 3 "$src/import.gyr" >"$tmp/page-size"
grep -Fq 'import env.memory' "$tmp/page-size"
grep -Fq 'maximum memory 3 pages' "$tmp/page-size"
compile atomic --release "$src/atomic.gyr"
compile poll --release --check-roots "$src/poll.gyr"
compile layout -O3 "$src/layout.gyr"
compile data -Os --asm "$src/data.gyr" >"$tmp/data.wat"
compile repeated -Os --asm "$src/repeated.gyr" >"$tmp/repeated.wat"
compile repeat_speed --release "$src/repeated.gyr"
compile repeat_raw -O0 --strip "$src/repeated.gyr"
grep -Fq '(start ' "$tmp/repeated.wat"
grep -Fq 'memory.fill' "$tmp/repeated.wat"
grep -Fq 'memory.copy' "$tmp/repeated.wat"
test "$(wc -c <"$tmp/repeated.wasm")" -lt 4096
test "$(wc -c <"$tmp/repeat_speed.wasm")" -lt "$(wc -c <"$tmp/repeat_raw.wasm")"
compile fill -Os --asm "$src/fill.gyr" >"$tmp/fill.wat"
compile fill_speed --release "$src/fill.gyr"
for fn in ones mask; do
    sed -n "/;; $fn\$/,/^  )\$/p" "$tmp/fill.wat" | grep -Fq memory.fill
done
test "$(grep -c 'memory.copy' "$tmp/fill.wat")" -lt 10
compile unpacked -O0 --strip "$src/data.gyr"
test "$(grep -c '  (data ' "$tmp/data.wat")" = 2
test "$(wc -c <"$tmp/data.wasm")" -lt "$(wc -c <"$tmp/unpacked.wasm")"
compile memory --release --check-roots "$src/memory.gyr"
compile crc --lib -O2 "$root/test/export/crc.gyr"
compile debug --lib -O0 "$src/values.gyr"
compile stripped --lib -O0 --strip "$src/values.gyr"
compile speed --lib --release --asm "$src/values.gyr" >"$tmp/speed.wat"
for bits in 8 16 32; do
    grep -q "i64.load${bits}_s" "$tmp/speed.wat"
    grep -q "i64.load${bits}_u" "$tmp/speed.wat"
    grep -q "i64.store${bits}" "$tmp/speed.wat"
done
compile size --lib -Oz "$src/values.gyr"
test "$(wc -c <"$tmp/size.wasm")" -lt "$(wc -c <"$tmp/stripped.wasm")"
compile bytes --lib --release "$root/examples/wasm_bytes"
compile bytes_size --lib -Os "$root/examples/wasm_bytes"
compile forward --lib --release "$src/forward.gyr"
compile forward_size --lib -Os "$src/forward.gyr"
compile guards --lib --release "$src/guards.gyr"
compile guards_size --lib -Os "$src/guards.gyr"
"$gyr" ir --host wasm32 --release --verify --after speed "$root/examples/wasm_bytes" >"$tmp/bytes.ir"
grep -q 'intrinsic simd.load' "$tmp/bytes.ir"
if grep -Eq 'check_le|check_sub .* : usize' "$tmp/bytes.ir"; then exit 1; fi
compile baseline -O1 --lib "$root/examples/wasm_bytes"
compile normal -O --lib "$root/examples/wasm_bytes"
cmp "$tmp/baseline.wasm" "$tmp/normal.wasm"
compile bind --lib --locked -O2 "$src/bind"
"$gyr" build --host wasm32-wasi --no-simd --lib --locked --verify -Os "$src/bind" -o "$tmp/bind-wasi.wasm"
"$gyr" cparse "$src/bind/include/math_api.h" >"$tmp/header"
grep -q 'abi wasm32: .*long 4, .*pointer 4, .*double 8/8' "$tmp/header"
grep -q 'struct Range: size 16, align 8' "$tmp/header"
"$gyr" bindgen --host wasm32-wasi --no-simd "$src/bind/include/math_api.h" >"$tmp/api"
grep -q 'pub const IS_WASI: i32 = 1' "$tmp/api"
grep -q 'pub const LANES: i32 = 1' "$tmp/api"
compile vectors --lib --release --asm "$src/vectors.gyr" >"$tmp/vectors.wat"
grep -q 'i16x8.extend_high_i8x16_u' "$tmp/vectors.wat"
grep -q 'i8x16.shuffle' "$tmp/vectors.wat"
grep -q 'i64x2.extend_low_i32x4_s' "$tmp/vectors.wat"
for bits in 8 16 32 64; do
    grep -Fq "v128.load${bits}_splat" "$tmp/vectors.wat"
done
compile portable --lib --release --no-simd "$src/vectors.gyr"
compile extend --release --asm "$root/test/stacks/extend.gyr" >"$tmp/extend.wat"
grep -q 'memory.copy' "$tmp/extend.wat"
compile simd --release "$root/test/simd/kernel.gyr"
compile scalar --release --no-simd "$root/test/simd/kernel.gyr"
compile lanes -O2 --asm "$root/test/simd/ops_neon.gyr" >"$tmp/lanes.wat"
grep -q 'i8x16.shuffle' "$tmp/lanes.wat"
grep -q 'v128.load' "$tmp/lanes.wat"
compile stacks --check-roots "$root/test/stacks/params.gyr"
compile async "$root/test/os/ticks.gyr"
"$gyr" build --verify --host wasm32-wasi --release "$src/files.gyr" -o "$tmp/files.wasm"
"$gyr" build --verify --host wasm32-wasi --release "$root/test/pools/stale.gyr" -o "$tmp/trap.wasm"
"$gyr" build --verify --target wasm32-wasip1 --asm --release "$root/test/host/hello.gyr" -o "$tmp/hello.wasm" >"$tmp/hello.wat"
grep -q '(export "_start"' "$tmp/hello.wat"
grep -q '(import "wasi_snapshot_preview1" "fd_write"' "$tmp/hello.wat"
"$gyr" build --target wasm32-unknown-unknown --verify -O2 -o "$tmp/alias.wasm" "$src/add.gyr"
cmp "$tmp/add.wasm" "$tmp/alias.wasm"
"$gyr" new --host wasm32-wasi "$tmp/project"
(cd "$tmp" && "$gyr" build project && test -s project.wasm)

reject() {
    message=$1
    shift
    if "$gyr" "$@" >"$tmp/out" 2>"$tmp/err"; then exit 1; fi
    grep -Fq -e "$message" "$tmp/err"
}
printf '\n[c]\nshared = ["libm.so.1"]\n' >>"$tmp/project/gyr.toml"
reject 'native [c] libraries cannot be linked' build --host wasm32 --verify -o "$tmp/rejected.wasm" "$tmp/project"
reject 'page count from 1 to 65536' build --host wasm32 --initial-pages 0 --asm "$src/pages.gyr"
reject 'page count from 1 to 65536' build --host wasm32 --max-pages 65537 --asm "$src/pages.gyr"
reject 'page count from 1 to 65536' build --host wasm32 --max-pages 3x --asm "$src/pages.gyr"
reject '--initial-pages 1 is too small' build --host wasm32 --release --asm --initial-pages 1 "$src/frames.gyr"
reject '--max-pages 2 is below' build --host wasm32 --asm --initial-pages 3 --max-pages 2 "$src/pages.gyr"
reject 'require a WebAssembly target' build --host native --asm --import-memory "$root/test/host/hello.gyr"
reject 'expected NAME=VALUE' run --host wasm32 --wasi-env =bad "$src/args.gyr"
reject 'expected NAME=VALUE' run --host wasm32 --wasi-env bad "$src/args.gyr"
reject 'expected PATH or PATH::GUEST' run --host wasm32 --wasi-dir ::. "$src/files.gyr"
reject 'expected PATH or PATH::GUEST' run --host wasm32 --wasi-dir "$tmp::" "$src/files.gyr"
reject 'require a WebAssembly target' lib matrix search --targets native --wasi-env TEST=value
reject 'require a WebAssembly target' run --host native --wasi-dir "$tmp" "$root/test/host/hello.gyr"
GYR_WASM_RUNNER='custom --wasi' reject 'custom runner' run --host wasm32 --wasi-env TEST=value "$src/args.gyr"

# The binary, including function signatures and internal references, has
# to work without the driver, a JS wrapper, or any WASI imports.
"$gyr" build --locked "$root/examples/wasm_cli" -o "$tmp/vm"

# Reuse the same output path and cache to distinguish the project and
# command-line profiles, including two spellings of the scalar option.
profile() {
    expected=$1
    shift
    GYR_CACHE="$tmp/cache" "$gyr" build --cache --lib --locked "$@" "$src/tiny/profile.gyr" -o "$tmp/profile.wasm" >"$tmp/cache.log"
    bounded 10 "$tmp/vm" "$tmp/profile.wasm" flags >"$tmp/out" || exit $?
    grep -qx "$expected" "$tmp/out"
}
profile 3
profile 2 -O1
profile 0 --release --no-simd
profile 0 --release -mno-simd128
grep -q '^image: hit' "$tmp/cache.log"
profile 3 -O0
grep -q '^image: hit' "$tmp/cache.log"
profile 3 -O0 --initial-pages 2
if grep -q '^image: hit' "$tmp/cache.log"; then exit 1; fi
profile 3 -O0 --initial-pages 2 --max-pages 4
if grep -q '^image: hit' "$tmp/cache.log"; then exit 1; fi
profile 3 -O0 --initial-pages 2 --max-pages 4
grep -q '^image: hit' "$tmp/cache.log"

bounded 10 "$tmp/vm" "$tmp/repeated.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/add.wasm" add 17 25 >"$tmp/out" || exit $?
grep -qx '42' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/select.wasm" smaller 17 42 >"$tmp/out" || exit $?
grep -qx '17' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/bits.wasm" trailing 0 >"$tmp/out" || exit $?
grep -qx '8' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/bits.wasm" left 1 >"$tmp/out" || exit $?
grep -qx '512' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/match.wasm" decide 44 >"$tmp/out" || exit $?
grep -qx '91' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/select.wasm" guarded 1 0 >"$tmp/out" || exit $?
grep -qx '42' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/choose.wasm" main 0 >"$tmp/out" || exit $?
grep -qx '4' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/choose.wasm" main 1 >"$tmp/out" || exit $?
grep -qx '2' "$tmp/out"
bounded 10 "$tmp/vm" --wasi "$tmp/frames_wasi.wasm" || exit $?
bounded 10 "$tmp/vm" "$tmp/recurse.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/layout.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/data.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/fill.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/atomic.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/memory.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/roots.wasm" main >"$tmp/out" || exit $?
grep -qx '18' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/signed_join.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/old_length.wasm" main >"$tmp/out" || exit $?
grep -qx '0' "$tmp/out"
bounded 10 "$tmp/vm" "$tmp/crc.wasm" gyr_add8 255 3 >"$tmp/out" || exit $?
grep -qx '2' "$tmp/out"
bounded 10 "$tmp/vm" --wasi "$tmp/hello.wasm" >"$tmp/out" || exit $?
grep -qx 'hello, world' "$tmp/out"

if GYR_WASM_RUNNER=none "$gyr" run --until 5s --host wasm32 "$root/test/host/hello.gyr" >"$tmp/out" 2>"$tmp/err"; then exit 1; fi
grep -q 'no WASI runner.*GYR_WASM_RUNNER' "$tmp/err"

# Preserve the full Gyr status even on engines with a smaller range,
# and make sure a short diagnostic write does not hide the statics.
check_status() {
    rc=0
    "$gyr" run --until 10s --host wasm32-wasi --verify --statics "$src/status.gyr" >"$tmp/out" 2>"$tmp/err" || rc=$?
    test "$rc" = 247
    printf message >"$tmp/expected"
    cmp "$tmp/expected" "$tmp/err"
    rc=0
    "$gyr" run --until 10s --host wasm32 --verify --statics "$root/test/pools/stale.gyr" >"$tmp/out" 2>"$tmp/err" || rc=$?
    test "$rc" = 136
    grep -q 'trap: stale at .*stale.gyr:20:' "$tmp/err"
    grep -q '@k .*ff ff' "$tmp/out"
    "$gyr" run --until 10s --host wasm32 --release --statics "$root/test/os/ticks.gyr" >"$tmp/out"
    grep -qx 'order bca' "$tmp/out"
    grep -q '@ORDER .*62 63 61' "$tmp/out"
}

# Exercise run, test, bench and error mapping even without Node or Wasmtime.
# Gyr expands a runner as a shell command. Use environment references so
# a path's own quotes and other shell metacharacters stay literal.
export GYR_VM_PATH="$tmp/vm"
export GYR_WASM_RUNNER
# shellcheck disable=SC2016
GYR_WASM_RUNNER='"$GYR_VM_PATH" --wasi'
check_status
"$gyr" run --until 10s --host wasm32 --verify --initial-pages 2 --max-pages 3 "$src/pages.gyr"
"$gyr" run --until 10s --host wasm32-wasi --verify --release "$src/repeated.gyr"
"$gyr" run --until 10s --host wasm32 --release --check-roots --verify "$src/poll.gyr"
"$gyr" run --until 10s --host wasm32 --verify --check-roots "$root/test/stacks/params.gyr"
"$gyr" run --until 10s --host wasm32 --release --check-roots "$root/test/stacks/extend.gyr"
"$gyr" run --until 10s --host wasm32 --release "$root/test/host/len_index_after_call.gyr"
rc=0
"$gyr" run --until 10s --target wasm32-wasi "$src/args.gyr" -- a 'two words' >"$tmp/out" || rc=$?
test "$rc" = 3
grep -qx 'two words' "$tmp/out"
rc=0
"$gyr" run --until 10s --host wasm32 --verify --release "$src/hook.gyr" >"$tmp/out" 2>"$tmp/err" || rc=$?
test "$rc" = 129
grep -qx div_zero "$tmp/out"
grep -q '^before gyr: trap: div_zero at .*hook.gyr:10:' "$tmp/err"
for opt in -O0 -Os --release; do
    "$gyr" run --until 10s --host wasm32 --verify "$opt" "$src/atomic.gyr"
done
for roots in '' --check-roots; do
    rc=0
    # shellcheck disable=SC2086
    "$gyr" run --until 10s --host wasm32 --verify --release $roots "$src/tiny/limit.gyr" >"$tmp/out" 2>"$tmp/err" || rc=$?
    test "$rc" = 137
    grep -q 'trap: stack at .*limit.gyr:8:' "$tmp/err"
done
rc=0
"$gyr" run --until 10s --host wasm32 --statics "$root/test/host/statics.gyr" >"$tmp/out" 2>&1 || rc=$?
test "$rc" = 9
grep -q '@COUNT .*09 00 00 00' "$tmp/out"
for feature in '' --no-simd; do
    # shellcheck disable=SC2086
    "$gyr" test --until 10s --host wasm32 --verify --release $feature "$root/test/simd/lanes.gyr"
    # shellcheck disable=SC2086
    "$gyr" test --until 10s --host wasm32 --verify --release $feature "$src/vectors.gyr"
done
"$gyr" test --until 10s --host wasm32 --release --verify "$root/std/encoding/cbor"
"$gyr" test --until 30s --host wasm32 --release --verify "$root/test/shader/lanes/tests"
"$gyr" test --until 10s --host wasm32 --verify --locked --filter disk_lock_publish_recover "$root/lib/raft/tests/disk.gyr"
"$gyr" test --until 20s --host wasm32 --verify --release --locked --filter short_and_empty_queries "$root/lib/search/tests"
"$gyr" bench --until 10s --host wasm32 --verify --runs 1 "$root/test/bench/timing.gyr"
# Whole-program timings must survive an unterminated line on stderr.
"$gyr" bench --until 10s --host wasm32 --verify --runs 1 "$src/status.gyr"

if command -v wasm-tools >/dev/null 2>&1; then
    for image in "$tmp"/*.wasm; do wasm-tools validate "$image"; done
    for image in portable scalar; do
        wasm-tools validate --features=-simd,-relaxed-simd "$tmp/$image.wasm"
    done
    for image in lanes hello vectors extend speed entry data fill select bits match particles external pages repeated; do
        wasm-tools parse "$tmp/$image.wat" -o "$tmp/rebuilt.wasm"
        cmp "$tmp/$image.wasm" "$tmp/rebuilt.wasm"
    done
fi
check_files() {
    grep -qx 'done' "$tmp/out"
    test ! -d "$1/inner"
    grep -qx outer "$1/top/result"
    grep -qx nested "$1/nested/result"
}
check_grants() {
    target="$tmp/$1 files '{image}"
    mkdir -p "$target/top" "$target/nested"
    GYR_WASM_RUNNER=$1 "$gyr" run --until 20s --host wasm32 --release --verify \
        --wasi-dir "$target::." --wasi-dir "$target/top::/data" --wasi-dir "$target/nested::/data/mounted" \
        --wasi-env HELLO=world --wasi-env SSL_CERT_FILE=inner/roots "$src/files.gyr" >"$tmp/out"
    check_files "$target"
    check_env "$1" test
    check_env "$1" bench --runs 1
    GYR_WASM_RUNNER=$1 "$gyr" lib matrix search --targets wasm --wasi-env TEST=value \
        --release --verify --json >"$tmp/matrix.json"
    grep -q '"target":"wasm32","status":"passed"' "$tmp/matrix.json"
}
check_env() {
    runner=$1
    shift
    UNGRANTED=private GYR_WASM_RUNNER=$runner "$gyr" "$@" --host wasm32-wasi --verify --until 20s \
        --wasi-env "TEST_ARG=a=b c'{dir}" --wasi-env EMPTY= "$src/grants.gyr"
}
if command -v wasmtime >/dev/null 2>&1; then
    check_grants wasmtime
    GYR_WASM_RUNNER="wasmtime run"
    check_status
    mkdir -p "$tmp/guest/top" "$tmp/guest/nested"
    bounded 20 wasmtime run --dir "$tmp/guest::." --dir "$tmp/guest/top::/data" \
        --dir "$tmp/guest/nested::/data/mounted" --env HELLO=world \
        --env SSL_CERT_FILE=inner/roots "$tmp/files.wasm" >"$tmp/out" || exit $?
    check_files "$tmp/guest"
fi
if command -v node >/dev/null 2>&1 && node -e 'process.exit(+process.versions.node.split(".")[0] < 18 ? 1 : 0)' 2>/dev/null; then
    bounded 20 node "$src/check.cjs" "$tmp" || exit $?
    bounded 10 node "$root/examples/wasm_bytes/run.mjs" "$tmp/bytes.wasm" >"$tmp/out" || exit $?
    printf '%s\n' '3 newlines' 'ONE LINE' 'TWO LINES' 'GYR & WASM' >"$tmp/expected"
    cmp "$tmp/expected" "$tmp/out"
    if node --no-warnings -e 'require("node:wasi")' 2>/dev/null; then
        check_grants node
        export GYR_NODE_PATH="$src/wasi.cjs"
        # shellcheck disable=SC2016
        GYR_WASM_RUNNER='node --no-warnings "$GYR_NODE_PATH"'
        check_status
        for feature in '' --no-simd; do
            # Wide vector fills also need to work after scalarization.
            # shellcheck disable=SC2086
            "$gyr" run --until 10s --host wasm32 --release --verify $feature "$root/test/simd/kernel.gyr"
        done
        printf 'one\r\ntwo\n' >"$tmp/in"
        "$gyr" run --until 10s --host wasm32-wasi --release "$root/test/os/dx/hello.gyr" <"$tmp/in" >"$tmp/out" 2>"$tmp/err"
        grep -qx 'num=42 hex=0x002a pi=3.14' "$tmp/out"
        grep -qx 'L1: one' "$tmp/out"
        grep -qx 'L2: two' "$tmp/out"
        grep -qx 'err: -7' "$tmp/err"
        mkdir -p "$tmp/preopen/top" "$tmp/preopen/nested"
        GYR_TEST_DIR="$tmp/preopen" bounded 10 node --no-warnings "$src/wasi.cjs" "$tmp/files.wasm" >"$tmp/out" || exit $?
        check_files "$tmp/preopen"
        if GYR_TEST_DIR='' bounded 10 node --no-warnings "$src/wasi.cjs" "$tmp/files.wasm" >"$tmp/out" 2>"$tmp/err"; then exit 1; fi
        grep -q 'trap: unwrap' "$tmp/err"
    fi
fi
