#!/bin/sh
# Windows x86-64 (docs/windows.md §8), what needs no other script's leg:
#
#  1. hello as a PE32+ file: at most bench/gates.txt's win_hello (4 KB) by
#     gyr build's line and by wc -c; gyr size's table and the image read
#     back (pe_dump's dumpbin layout) against expected/hello.size.txt;
#     with LLVM's llvm-readobj (LLVM_READOBJ, else on PATH, else Homebrew's;
#     skipped without one) its headers, sections, imports and unwind
#     records against expected/hello.readobj.txt, an independent reader's;
#     test/debug/host/small.gyr built --debug, its sections and symbol table
#     read back, against expected/debug.size.txt;
#  2. probe.gyr's listing: a frame of more than a page probes its pages
#     before rsp moves (docs/windows.md §4.5), against expected/probe.asm.txt;
#     a thread's TLS read through gs, against expected/tls.asm.txt;
#  3. lib/winlib.gyr as a DLL (docs/windows.md §3.4): gyr build --lib's
#     summary, the DLL read back and winlib.h, against expected/winlib.lib.txt;
#  4. with GYR_WINDOWS (docs/windows.md §6): on the machine, hello, main's
#     status, an errno (a write to a handle that is not one), --statics, a
#     trap, a fault (a load from address 0) as 128 + SIGSEGV, a data
#     stack's guard, a recursion into main's stack's guard (plain: a fault;
#     --check-roots: the trap naming it), and probe.gyr, each against
#     expected/NAME.run.txt; cimport/ (C functions of four DLLs, callbacks,
#     §2.1, §2.2) and bindgen/ (use c.wincrt); winlib.dll beside lib/use's
#     image, which imports it (and its trap), and called from PowerShell's
#     P/Invoke (lib/pinvoke.ps1), against expected/lib.run.txt; skipped
#     with a line without it.
#
# usage: sh test/windows/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/windows
exp=$here/expected
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-windows.XXXXXX")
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
			sed 's/^\(gyr: fault: exception 0x[0-9a-f]*\) at 0x[0-9a-f]*$/\1 at ADDR/' "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	golden "$name" "$tmp/actual"
}

# 1. hello's size and the image read back
line=$(awk '$1 == "win_hello" { print $2 }' "$root/bench/gates.txt")
"$gyr" build --host $h -o "$tmp/hello.exe" "$root/bench/host/hello.gyr" >"$tmp/build" 2>&1 ||
	{ echo "FAIL hello: gyr build:"; sed 's/^/  /' "$tmp/build"; fail=$((fail + 1)); }
said=$(sed -n 's/.* \([0-9]*\) bytes$/\1/p' "$tmp/build")
real=$(wc -c <"$tmp/hello.exe" | tr -d ' ')
if [ -z "$line" ] || [ "$said" != "$real" ] || [ "$real" -gt "$line" ]; then
	echo "FAIL hello: $real bytes (gyr build said ${said:-nothing}), the line is ${line:-missing}"
	fail=$((fail + 1))
else
	echo "windows: hello is $real bytes as a PE32+ file (win_hello: at most $line)"
fi
(cd "$root/bench/host" && "$gyr" size --host $h hello.gyr) >"$tmp/size" 2>&1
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

# the DWARF of --debug in sections of their ELF names, a long one in the
# string table after the COFF symbols, as MinGW's images (docs/windows.md §3.5)
(cd "$root/test/debug/host" && "$gyr" size --debug --host $h small.gyr) 2>&1 |
	sed -n '/^PE32+ IMAGE DUMP/,/^Section contains/p' |
	sed -e 's/^\( *\)[0-9A-F]\{8\} checksum$/\1CHECKSUM checksum/' \
	    -e '/^\.debug_line_str name$/{n;s/^ *[0-9A-F]* virtual size$/    SIZE virtual size/;}' >"$tmp/dbgsize"
# the checksum covers the DWARF, which names std's lines; .debug_line_str
# holds the directories, so its size follows where the tree is checked out
golden debug.size.txt "$tmp/dbgsize"

# 2. the probe of a large frame
"$gyr" build --host $h --asm "$here/probe.gyr" 2>&1 | awk '/<main>:/ { on = 1 } on && n++ < 12' >"$tmp/asm"
golden probe.asm.txt "$tmp/asm"
# a thread's TLS base: the TEB's slot through gs (docs/windows.md §4.6),
# the listing naming the segment
"$gyr" build --host $h --asm "$root/test/threads/spawn.gyr" 2>&1 |
	awk '/<__gyr_thread_exit>:/ { on = 1 } on && n++ < 6' >"$tmp/tls"
golden tls.asm.txt "$tmp/tls"

# Main and workers commit pages as they grow. Neither a push nor a bulk
# copy may commit the guard at the end of a reservation.
case $(uname -s) in
MINGW*|MSYS*|CYGWIN*)
	ran=$((ran + 1))
	if ! bounded 90 "$gyr" run --host "$h" --until 30s "$here/worker_stacks.gyr"; then
		echo "FAIL Windows data stack commitment"
		fail=$((fail + 1))
	fi
	for c in over extend; do
		run "$c.run.txt" "$root/test/host/reserve/over" "$gyr" run --host "$h" --until 20s "$c.gyr"
	done ;;
esac

# 3. a Gyr DLL (docs/windows.md §3.4): its summary, header and read-back
mkdir -p "$tmp/lib"
(cd "$tmp/lib" && "$gyr" build --lib --host $h -o winlib.dll "$here/lib/winlib.gyr" &&
	cat winlib.h) >"$tmp/libsum" 2>&1
golden winlib.lib.txt "$tmp/libsum"
"$gyr" build --host $h -o "$tmp/lib/use.exe" "$here/lib/use" >"$tmp/usebuild" 2>&1 ||
	{ echo "FAIL lib/use: gyr build:"; sed 's/^/  /' "$tmp/usebuild"; fail=$((fail + 1)); }
cp "$here/lib/pinvoke.ps1" "$tmp/lib/"

# windir NAME DIR PS: DIR copied to the Windows machine (a directory of its
# own under GYR_WIN_DIR, as remote.sh's plain path makes) and the
# PowerShell commands PS run there, in it; their output and status against
# NAME. For what one image over the runner cannot do: a DLL beside it.
windir() {
	wh=${GYR_WIN_HOST:-gyr-win}
	wssh=${GYR_WIN_SSH:-ssh}
	wscp=$(printf '%s' "$wssh" | sed 's/^ssh/scp/')
	wdir=${GYR_WIN_DIR:-'C:\gyr'}
	wid=dir-$$-$(date +%s)
	rm -rf "$tmp/$wid" && cp -R "$2" "$tmp/$wid"
	# shellcheck disable=SC2086
	bounded 120 $wscp -q -r -o LogLevel=ERROR "$tmp/$wid" "$wh:$(printf '%s' "$wdir" | tr '\\' '/')/" </dev/null
	enc=$(printf "\$ProgressPreference = 'SilentlyContinue'\nSet-Location '%s\\\\%s'\n%s\n" "$wdir" "$wid" "$3" | iconv -f UTF-8 -t UTF-16LE | base64 | tr -d '\n')
	# shellcheck disable=SC2086
	bounded 300 $wssh -o LogLevel=ERROR "$wh" "powershell -NoProfile -NonInteractive -EncodedCommand $enc; \
\$c = \$LASTEXITCODE; Set-Location \\; Remove-Item -Recurse -Force '$wdir\\$wid' -ErrorAction SilentlyContinue; exit \$c" \
		</dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		tr -d '\r' <"$tmp/out"
		[ -s "$tmp/err" ] && { echo "--- stderr"; tr -d '\r' <"$tmp/err"; }
		echo "--- exit $code"
	} >"$tmp/actual"
	golden "$1" "$tmp/actual"
}

# 4. on a Windows machine
if [ -n "${GYR_WINDOWS:-}" ]; then
	# C functions of Windows's DLLs (docs/windows.md §2.1, §2.2)
	run cimport.run.txt "$here" "$gyr" run --host $h --until 20s cimport
	run bindgen.run.txt "$here" "$gyr" run --host $h --until 20s bindgen
	# the DLL from a Gyr image, its trap, and from PowerShell's P/Invoke;
	# the trap's stderr through a file by cmd.exe and printed after the run,
	# as PowerShell's 2>&1 reads the two pipes apart and so put the trap's
	# line among the stdout lines at random
	windir lib.run.txt "$tmp/lib" '.\use.exe; "exit $LASTEXITCODE"
cmd /c ".\use.exe 0 2>err.txt"; $c = $LASTEXITCODE; Get-Content err.txt; "exit $c"
& powershell -NoProfile -ExecutionPolicy Bypass -File .\pinvoke.ps1; exit $LASTEXITCODE'
	cat >"$tmp/status.gyr" <<'EOF'
fn main() -> u8 {
    42
}
EOF
	cat >"$tmp/ebadf.gyr" <<'EOF'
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
	cat >"$tmp/trap.gyr" <<'EOF'
fn add(a: u8, b: u8) -> u8 { a + b }

fn main() -> u8 { add(200, 100) }
EOF
	cat >"$tmp/fault.gyr" <<'EOF'
use hal.host

fn main() -> u8 { host.mem_u8(0) }
EOF
	run hello.run.txt "$root/bench/host" "$gyr" run --host $h --until 20s hello.gyr
	for c in status ebadf trap fault; do
		run "$c.run.txt" "$tmp" "$gyr" run --host $h --until 20s "$c.gyr"
	done
	run statics.run.txt "$root/test/host" "$gyr" run --host $h --statics --until 20s statics.gyr
	run over.run.txt "$root/test/host/reserve/over" "$gyr" run --host $h --until 20s over.gyr
	run deep.run.txt "$root/test/host/roots" "$gyr" run --host $h --until 20s deep.gyr
	run deep_roots.run.txt "$root/test/host/roots" "$gyr" run --host $h --check-roots --no-root-check \
		--until 20s deep.gyr
	run probe.run.txt "$here" "$gyr" run --host $h --until 20s probe.gyr
else
	echo "windows: the runs skipped: GYR_WINDOWS names no Windows machine (docs/windows.md §6)"
fi
echo "windows: $ran compared, $fail differ"
[ "$fail" -eq 0 ]
