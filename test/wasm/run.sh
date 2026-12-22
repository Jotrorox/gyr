#!/bin/sh
# A command-line guest with no host imports. Emit the tiny wasm binary
# directly so these checks need neither a .wat assembler nor a JS engine.
set -eu
gyr=$1
root=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-wasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
. "$root/test/timeout.sh"
for target in linux-aarch64 linux-x86_64 macos-aarch64 windows-x86_64; do
    "$gyr" build --locked --host "$target" "$root/examples/wasm_cli" -o "$tmp/$target"
done
# Each check below runs on the normal build, then on the --release one, whose
# largest function is over the range analysis's limit (OPT_RANGE_MAX_CELLS).
check_guests() {
    run=$1
    # (func (export "add") (param i32 i32) (result i32) local.get 0 local.get 1 i32.add)
    printf '\000asm\001\000\000\000\001\007\001\140\002\177\177\001\177\003\002\001\000\007\007\001\003add\000\000\012\011\001\007\000\040\000\040\001\152\013' >"$tmp/add.wasm"
    bounded 10 "$run" "$tmp/add.wasm" add 17 25 >"$tmp/out" || exit $?
    grep -qx '42' "$tmp/out"
    bounded 10 "$run" "$tmp/add.wasm" add 2147483647 1 >"$tmp/out" || exit $?
    grep -qx -- '-2147483648' "$tmp/out"
    if bounded 10 "$run" "$tmp/add.wasm" add 1 2 3 2>"$tmp/err"; then exit 1; fi
    grep -q 'argument types or count' "$tmp/err"
    if bounded 10 "$run" "$tmp/add.wasm" absent 2>"$tmp/err"; then exit 1; fi
    grep -q 'no such exported function' "$tmp/err"
    # (func (export "pair") (result i32 v128) i32.const -3 v128.const i32x4 1 2 3 4)
    printf '\000asm\001\000\000\000\001\006\001\140\000\002\177\173\003\002\001\000\007\010\001\004pair\000\000\012\030\001\026\000A\175\375\014\001\000\000\000\002\000\000\000\003\000\000\000\004\000\000\000\013' >"$tmp/pair.wasm"
    bounded 10 "$run" "$tmp/pair.wasm" pair >"$tmp/out" || exit $?
    printf '%s\n' -3 0x00000004000000030000000200000001 >"$tmp/expected"
    cmp "$tmp/out" "$tmp/expected"

    # Preview 1 _start reads up to 32 bytes, writes them to stdout and exits 7.
    # A guest cannot opt itself into WASI or read stdin without permission.
    printf '\000asm\001\000\000\000\001\020\003\140\004\177\177\177\177\001\177\140\001\177\000\140\000\000\002g\003\026wasi_snapshot_preview\061\007fd_read\000\000\026wasi_snapshot_preview\061\010fd_write\000\000\026wasi_snapshot_preview\061\011proc_exit\000\001\003\002\001\002\005\003\001\000\001\007\023\002\006memory\002\000\006_start\000\003\012\066\001\064\000A\000A\020\066\002\000A\004A\040\066\002\000A\000A\000A\001A\010\020\000\032A\004A\010\050\002\000\066\002\000A\001A\000A\001A\010\020\001\032A\007\020\002\013' >"$tmp/echo.wasm"
    if bounded 10 "$run" "$tmp/echo.wasm" _start 2>"$tmp/err"; then exit 1; fi
    grep -q 'import not enabled' "$tmp/err"
    printf 'WASI echo\n' >"$tmp/input"
    rc=0
    bounded 10 "$run" --wasi "$tmp/echo.wasm" <"$tmp/input" >"$tmp/out" || rc=$?
    test "$rc" = 7
    test ! -s "$tmp/out"
    rc=0
    bounded 10 "$run" --wasi-stdin "$tmp/echo.wasm" <"$tmp/input" >"$tmp/out" || rc=$?
    test "$rc" = 7
    cmp "$tmp/input" "$tmp/out"

    # A guest worker calls proc_exit(tid + 12). The first child gets tid 1.
    printf '\000asm\001\000\000\000\001\022\004\140\001\177\001\177\140\001\177\000\140\000\000\140\002\177\177\000\002\070\002\004wasi\014thread\055spawn\000\000\026wasi_snapshot_preview\061\011proc_exit\000\001\003\003\002\002\003\005\004\001\003\001\001\007\047\003\006memory\002\000\006_start\000\002\021wasi_thread_start\000\003\012\023\002\007\000A\014\020\000\032\013\011\000\040\000\040\001j\020\001\013\000\025\004name\001\016\002\000\005spawn\001\004exit' >"$tmp/worker.wasm"
    if bounded 10 "$run" --wasi "$tmp/worker.wasm" 2>"$tmp/err"; then exit 1; fi
    grep -q 'import not enabled' "$tmp/err"
    rc=0
    bounded 10 "$run" --wasi-threads "$tmp/worker.wasm" || rc=$?
    test "$rc" = 13

    # A Preview 2 component lifts run-main and exports wasi:cli/run@0.2.0.
    printf '\000asm\015\000\001\000\001\064\000asm\001\000\000\000\001\005\001\140\000\001\177\003\002\001\000\007\014\001\010run\055main\000\000\012\006\001\004\000A\000\013\000\011\004name\000\002\001M\002\004\001\000\000\000\006\016\001\000\000\001\000\010run\055main\007\010\002j\000\000\100\000\000\000\010\006\001\000\000\000\000\001\005\012\001\001\001\000\003run\001\000\013\030\001\000\022wasi\072cli\057run\100\060\056\062\056\060\005\000\000' >"$tmp/command.wasm"
    bounded 10 "$run" --wasi "$tmp/command.wasm" || exit $?
    bounded 10 "$run" --wasi2 "$tmp/command.wasm" || exit $?
    if bounded 10 "$run" "$tmp/command.wasm" run-main 2>"$tmp/err"; then exit 1; fi
    grep -q 'malformed module' "$tmp/err"
}

"$gyr" build --locked "$root/examples/wasm_cli" -o "$tmp/normal"
check_guests "$tmp/normal"
"$gyr" build --locked --no-cache --release "$root/examples/wasm_cli" -o "$tmp/release"
check_guests "$tmp/release"

"$gyr" build --locked "$root/examples/wasm_plugin" -o "$tmp/plugin"
# The plugin host says which import it cannot serve.
fixture="$root/lib/wasm/test_host/tests"
if bounded 10 "$tmp/plugin" "$fixture/plugin.wasm" "$fixture/host.wit" 2>"$tmp/err"; then exit 1; fi
grep -q "rift:plugin/players@0.3.0: the host's WIT does not declare this interface" "$tmp/err"
# The full conformance component asks for services the example never grants.
fixture="$root/lib/wasm/test_rift/tests"
if bounded 10 "$tmp/plugin" "$fixture/rift.wasm" "$fixture/rift.wit" 2>"$tmp/err"; then exit 1; fi
grep -q 'MissingImport.*the host does not implement' "$tmp/err"
