#!/bin/sh
# The DWARF of the host images and gyr debug on them (docs/debug.md §14.8,
# Phase 4 task 85):
#
#  1. llvm-dwarfdump --verify (or Xcode's) finds no error in the DWARF of
#     test/debug/host/small.gyr, types.gyr and the Phase 3 web server
#     (test/os/http) on each host: the Linux images' ELF64 files, the
#     Mach-O's dSYM, the Windows image's PE32+ file (docs/windows.md §3.5);
#  2. gyr debug --dump of small.gyr on the AArch64 hosts and Windows against
#     expected/small.HOST.txt (the golden cases small.gyr and types.gyr hold
#     linux-x86_64's and linux-aarch64's);
#  3. readelf --debug-dump=info of small.gyr on both Linux hosts against
#     expected/small.HOST.readelf.txt (binutils' readelf, else one in
#     GYR_CONTAINER_GDB), with no warning;
#  4. gdb — natively on a Linux machine whose host it is, and for
#     linux-aarch64 in GYR_CONTAINER_GDB (`podman run --rm -i
#     --security-opt seccomp=unconfined -v {dir}:{dir} -v {root}:{root}:ro
#     -w {dir} localhost/debian-gdb:arm64`: {dir} the session's directory,
#     {root} the tree's, for the sources) — run by gyr debug on the web server:
#     it stops in serve (an inlined frame of serve.poll), prints req.path
#     as a string view through the printers, conn as a typed fd, the
#     task's locals; and on small.gyr a bits register with its fields;
#  5. the same in lldb on macOS natively.
#
# Each leg without its tool is skipped with a line.
#
# usage: test/debug/host.sh GYR ROOT   (UPDATE=1 rewrites expected/)

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
here=$root/test/debug/host
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-dbghost.XXXXXX")
tmp=$(cd "$tmp" && pwd -P)
trap 'rm -rf "$tmp"' EXIT INT TERM
fails=0

say() { echo "debug-host: $*"; }
bad() {
	echo "FAIL debug-host: $*"
	fails=$((fails + 1))
}

# addresses, process numbers, the machine's paths and lldb's version-dependent
# indentation of backtrace frames out of a transcript
# (and on Windows: the root's C:/ name, which gyr writes, and the \r\n of a
# MinGW readelf)
case $(uname -s) in MINGW* | MSYS* | CYGWIN*) wroot=$(cygpath -m "$root") ;; *) wroot=$root ;; esac
norm() {
	tr -d '\r' | sed -e 's/0x[0-9a-f][0-9a-f]*/0x…/g' -e 's/[Pp]rocess [0-9][0-9]*/process N/g' \
	    -e "s|$tmp|TMP|g" -e "s|$root|ROOT|g" -e "s|$wroot|ROOT|g" \
	    -e '/^warning: Error disabling address space/d' \
	    -e '/^Error disabling address space/d' \
	    -e 's/^ *\* *frame #/* frame #/' -e 's/^ *frame #/  frame #/'
}

golden() {   # NAME FILE
	if [ "${UPDATE:-}" = 1 ]; then
		cp "$2" "$here/expected/$1"
		say "wrote expected/$1"
	elif diff -u "$here/expected/$1" "$2" >"$tmp/diff" 2>&1; then
		say "$1 as expected"
	else
		bad "$1 differs from expected/$1:"
		head -40 "$tmp/diff"
	fi
}

hosts="linux-aarch64 linux-x86_64 macos-aarch64 windows-x86_64"

# ---- 1. llvm-dwarfdump --verify ----------------------------------------------
dd=$(command -v llvm-dwarfdump 2>/dev/null || xcrun --find llvm-dwarfdump 2>/dev/null || true)
if [ -z "$dd" ]; then
	say "skipped the DWARF verifier: no llvm-dwarfdump here"
else
	for h in $hosts; do
		for p in "$here/small.gyr" "$here/types.gyr" "$root/test/os/http/http.gyr"; do
			n=$(basename "$p" .gyr)
			if ! (cd "$(dirname "$p")" && "$gyr" build --host "$h" --debug "$p" -o "$tmp/$n.$h" >/dev/null); then
				bad "$n for $h does not build with --debug"
				continue
			fi
			f=$tmp/$n.$h
			[ "$h" = macos-aarch64 ] && f=$tmp/$n.$h.dSYM/Contents/Resources/DWARF/$n.$h
			if "$dd" --verify "$f" >"$tmp/verify" 2>&1 && grep -q '^No errors' "$tmp/verify"; then
				say "$n on $h: llvm-dwarfdump --verify finds no error"
			else
				bad "$n on $h: llvm-dwarfdump --verify:"
				grep -i error "$tmp/verify" | head -10
			fi
		done
	done
fi

# ---- 2. gyr's own dump ----------------------------------------------------------
for h in linux-aarch64 macos-aarch64 windows-x86_64; do
	(cd "$here" && "$gyr" debug --dump --host "$h" small.gyr) >"$tmp/dump" 2>&1 || bad "gyr debug --dump of small.gyr on $h failed"
	golden "small.$h.txt" "$tmp/dump"
	(cd "$here" && "$gyr" debug --dump --host "$h" "$here/small.gyr") >"$tmp/absolute" 2>&1 &&
		cmp "$tmp/dump" "$tmp/absolute" || bad "$h: absolute source path changed the DWARF dump"
done

# ---- 3. readelf ----------------------------------------------------------------
ctr=$(printf '%s' "${GYR_CONTAINER_GDB:-}" | sed -e "s|{dir}|$tmp|g" -e "s|{root}|$root|g")
if readelf --version 2>/dev/null | grep -q 'GNU readelf'; then
	readelf=readelf
elif [ -n "$ctr" ]; then
	readelf="$ctr readelf"
else
	readelf=
fi
if [ -z "$readelf" ]; then
	say "skipped readelf: no GNU readelf here and no GYR_CONTAINER_GDB"
else
	for h in linux-aarch64 linux-x86_64; do
		(cd "$here" && "$gyr" build --host "$h" --debug small.gyr -o "$tmp/small.$h" >/dev/null) || bad "small for $h"
		$readelf --debug-dump=info "$tmp/small.$h" >"$tmp/re.raw" 2>"$tmp/re.err"
		if [ -s "$tmp/re.err" ]; then
			bad "readelf warns on small.$h:"
			head -5 "$tmp/re.err"
		fi
		norm <"$tmp/re.raw" | sed -e '/^$/d' -e 's/^.*file format.*$//' >"$tmp/re"
		golden "small.$h.readelf.txt" "$tmp/re"
	done
fi

# ---- 4, 5. gdb and lldb through gyr debug ----------------------------------------
session() {   # HOST DEBUGGER REAL PROGRAM CMDS NAME
	cp "$here/$5" "$tmp/$5"
	cp "$root/test/debug/host/batch.sh" "$tmp/batch.sh"
	if [ "$2" = lldb ]; then
		export GYR_LLDB="$tmp/batch.sh"
		unset GYR_GDB
	else
		export GYR_GDB="$tmp/batch.sh"
		unset GYR_LLDB
	fi
	(cd "$tmp" && GYR_DEBUG_REAL="$3" GYR_DEBUG_CMDS="$tmp/$5" bounded 180 "$gyr" debug --host "$1" --debugger "$2" "$4") \
		>"$tmp/session.raw" 2>&1
	norm <"$tmp/session.raw" | sed -e '1d' >"$tmp/session"
	golden "$6" "$tmp/session"
}

os=$(uname -s) arch=$(uname -m)
for h in linux-x86_64 linux-aarch64; do
	real=
	case "$os.$arch.$h" in
	Linux.x86_64.linux-x86_64 | Linux.aarch64.linux-aarch64)
		real=$(command -v gdb 2>/dev/null || command -v gdb-multiarch 2>/dev/null || true) ;;
	*.linux-aarch64)
		[ -n "$ctr" ] && real="$ctr gdb" ;;
	esac
	if [ -z "$real" ]; then
		say "skipped gdb on $h: no gdb that runs its images here (natively, or GYR_CONTAINER_GDB for linux-aarch64)"
		continue
	fi
	session "$h" gdb "$real" "$root/test/os/http/http.gyr" serve.gdb "serve.$h.gdb.txt"
	session "$h" gdb "$real" "$here/small.gyr" bits.gdb "bits.$h.gdb.txt"
done
if [ "$os.$arch" = Darwin.arm64 ] && command -v lldb >/dev/null 2>&1; then
	session macos-aarch64 lldb lldb "$root/test/os/http/http.gyr" serve.lldb serve.macos-aarch64.lldb.txt
	session macos-aarch64 lldb lldb "$here/small.gyr" bits.lldb bits.macos-aarch64.lldb.txt
else
	say "skipped lldb on macos-aarch64: not an Apple silicon Mac with lldb"
fi

[ $fails -eq 0 ] && say "ok" || say "$fails failed"
[ $fails -eq 0 ]
