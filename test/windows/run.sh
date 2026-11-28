#!/bin/sh
# Windows x86-64 (docs/windows.md §8), what needs no other script's leg:
#
#  1. hello as a PE32+ file: at most bench/gates.txt's win_hello (4 KB) by
#     mote build's line and by wc -c; mote size's table and the image read
#     back (pe_dump's dumpbin layout) against expected/hello.size.txt;
#     with LLVM's llvm-readobj (LLVM_READOBJ, else on PATH, else Homebrew's;
#     skipped without one) its headers, sections, imports and unwind
#     records against expected/hello.readobj.txt, an independent reader's;
#  2. probe.mt's listing: a frame of more than a page probes its pages
#     before rsp moves (docs/windows.md §4.5), against expected/probe.asm.txt;
#     a thread's TLS read through gs, against expected/tls.asm.txt;
#  3. with MOTE_WINDOWS (docs/windows.md §6): on the machine, hello, main's
#     status, an errno (a write to a handle that is not one), --statics, a
#     trap, a fault (a load from address 0) as 128 + SIGSEGV, a data
#     stack's guard, a recursion into main's stack's guard (plain: a fault;
#     --check-roots: the trap naming it), and probe.mt, each against
#     expected/NAME.run.txt; skipped with a line without it.
#
# usage: sh test/windows/run.sh MOTE ROOT     (UPDATE=1 rewrites the goldens)
set -u

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/windows
exp=$here/expected
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-windows.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$exp"
fail=0
ran=0
h=windows-x86_64

golden() {   # golden NAME FILE: FILE against $exp/NAME
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$exp/$1" ] || ! cmp -s "$exp/$1" "$2"; then
			cp "$2" "$exp/$1"
			echo "UPDATED test/windows/expected/$1"
		fi
	elif ! diff -u "$exp/$1" "$2" >"$tmp/diff"; then
		echo "FAIL test/windows/expected/$1 differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

# run NAME DIR CMD...: CMD in DIR, its stdout, stderr and status against NAME
run() {
	name=$1
	dir=$2
	shift 2
	(cd "$dir" && bounded 300 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			# a fault's address moves with the image (ASLR)
			sed 's/^\(mote: fault: exception 0x[0-9a-f]*\) at 0x[0-9a-f]*$/\1 at ADDR/' "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	golden "$name" "$tmp/actual"
}

# 1. hello's size and the image read back
line=$(awk '$1 == "win_hello" { print $2 }' "$root/bench/gates.txt")
"$mote" build --host $h -o "$tmp/hello.exe" "$root/bench/host/hello.mt" >"$tmp/build" 2>&1 ||
	{ echo "FAIL hello: mote build:"; sed 's/^/  /' "$tmp/build"; fail=$((fail + 1)); }
said=$(sed -n 's/.* \([0-9]*\) bytes$/\1/p' "$tmp/build")
real=$(wc -c <"$tmp/hello.exe" | tr -d ' ')
if [ -z "$line" ] || [ "$said" != "$real" ] || [ "$real" -gt "$line" ]; then
	echo "FAIL hello: $real bytes (mote build said ${said:-nothing}), the line is ${line:-missing}"
	fail=$((fail + 1))
else
	echo "windows: hello is $real bytes as a PE32+ file (win_hello: at most $line)"
fi
(cd "$root/bench/host" && "$mote" size --host $h hello.mt) >"$tmp/size" 2>&1
golden hello.size.txt "$tmp/size"
ro=${LLVM_READOBJ:-}
[ -z "$ro" ] && ro=$(command -v llvm-readobj 2>/dev/null)
[ -z "$ro" ] && for c in /opt/homebrew/opt/llvm/bin/llvm-readobj /opt/homebrew/Cellar/llvm*/*/bin/llvm-readobj \
	/usr/lib/llvm-*/bin/llvm-readobj; do [ -x "$c" ] && ro=$c && break; done
if [ -n "$ro" ]; then
	"$ro" --file-headers --sections --coff-imports --unwind "$tmp/hello.exe" 2>&1 |
		sed 's|^File: .*|File: hello.exe|' >"$tmp/readobj"
	golden hello.readobj.txt "$tmp/readobj"
else
	echo "windows: llvm-readobj's view of hello skipped: no llvm-readobj (LLVM_READOBJ)"
fi

# 2. the probe of a large frame
"$mote" build --host $h --asm "$here/probe.mt" 2>&1 | awk '/<main>:/ { on = 1 } on && n++ < 12' >"$tmp/asm"
golden probe.asm.txt "$tmp/asm"
# a thread's TLS base: the TEB's slot through gs (docs/windows.md §4.6),
# the listing naming the segment
"$mote" build --host $h --asm "$root/test/threads/spawn.mt" 2>&1 |
	awk '/<__mote_thread_exit>:/ { on = 1 } on && n++ < 6' >"$tmp/tls"
golden tls.asm.txt "$tmp/tls"

# 3. on a Windows machine
if [ -n "${MOTE_WINDOWS:-}" ]; then
	cat >"$tmp/status.mt" <<'EOF'
fn main() -> u8 {
    42
}
EOF
	cat >"$tmp/ebadf.mt" <<'EOF'
use hal.host.{fd_from_raw, fd_into_raw}

fn main() -> u8 {
    let bad = fd_from_raw(0x3FFF_FFF0)   // no handle (99 may be one, of another kind)
    let r = sys_write(&bad, "lost\n")
    let _ = fd_into_raw(bad)
    match r {
        Ok(_) => 0,
        Err(e) => e.code as u8,
    }
}
EOF
	cat >"$tmp/trap.mt" <<'EOF'
fn add(a: u8, b: u8) -> u8 { a + b }

fn main() -> u8 { add(200, 100) }
EOF
	cat >"$tmp/fault.mt" <<'EOF'
use hal.host

fn main() -> u8 { host.mem_u8(0) }
EOF
	run hello.run.txt "$root/bench/host" "$mote" run --host $h --until 20s hello.mt
	for c in status ebadf trap fault; do
		run "$c.run.txt" "$tmp" "$mote" run --host $h --until 20s "$c.mt"
	done
	run statics.run.txt "$root/test/host" "$mote" run --host $h --statics --until 20s statics.mt
	run over.run.txt "$root/test/host/reserve/over" "$mote" run --host $h --until 20s over.mt
	run deep.run.txt "$root/test/host/roots" "$mote" run --host $h --until 20s deep.mt
	run deep_roots.run.txt "$root/test/host/roots" "$mote" run --host $h --check-roots --no-root-check \
		--until 20s deep.mt
	run probe.run.txt "$here" "$mote" run --host $h --until 20s probe.mt
else
	echo "windows: the runs skipped: MOTE_WINDOWS names no Windows machine (docs/windows.md §6)"
fi
echo "windows: $ran compared, $fail differ"
[ "$fail" -eq 0 ]
