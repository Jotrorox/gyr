#!/bin/sh
# Shared libraries both ways on the AArch64 hosts (docs/host.md §19,
# docs/export.md §11, Phase 4 task 83):
#
#  - test/hw/host/libm, a program that imports libm's hypot and zlib's
#    crc32 through bindgen ([c] shared = ["m", "z"]): a Mach-O with a second
#    LC_LOAD_DYLIB, run natively on a Mac, and a dynamic ELF run in
#    GYR_CONTAINER_DYNAMIC (a container whose system has glibc's loader,
#    libm and libz), each against libm.out;
#  - test/export/crc.gyr as libcrc.dylib and libcrc.so, its summary, header
#    and read-back against expected/HOST.lib.txt (UPDATE=1 rewrites them);
#    the .dylib called from test/export/c/host.c built by the system's C
#    compiler (CC, default cc) and from a Python ctypes one-liner (python3, a
#    test-only tool), the .so from host.c built by `zig cc -target
#    aarch64-linux-gnu` (ZIG, default zig) and run in GYR_CONTAINER_DYNAMIC,
#    and from Python in GYR_CONTAINER_PYTHON;
#  - test/hw/host/stack.gyr, a library with a data stack (its lazy start),
#    called from stack.c the same ways;
#  - test/hw/host/hfa, structs by value across the C ABI (docs/cabi.md
#    §4.2): test/hw/host/hfa.c built as libhfa.dylib by CC beside the
#    image, its output against hfa.out (macos-aarch64 natively); it calls
#    the image's #[c_callback] fns back with the same shapes.
#
# GYR_CONTAINER_DYNAMIC is a command as GYR_CONTAINER is ({dir}, {name}),
# e.g. `podman run --rm --init --pull=never -v {dir}:/w:ro
# localhost/debian:arm64 /w/{name}` (debian:12-slim for arm64, tagged).
# GYR_CONTAINER_PYTHON mounts {dir} at /w in an image with python3, e.g.
# `podman run --rm --init --pull=never -v {dir}:/w:ro
# localhost/debian-python:arm64` (debian:12-slim with python3-minimal), and
# the script appends `python3 -I -c …`. Each half is skipped with a line
# where what it needs is not here.
#
#   sh test/hw/host/run.sh GYR ROOT

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$PWD/$root ;; esac
. "$root/test/timeout.sh"
CC=${CC:-cc}
ZIG=${ZIG:-zig}
here=$root/test/hw/host
fail=0
pass=0
ok() { pass=$((pass + 1)); echo "ok    $1"; }
bad() { fail=$((fail + 1)); echo "FAIL  $1"; }
skip() { echo "skip  $1"; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-hwhost.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case $(uname -s)-$(uname -m) in
Darwin-arm64) native=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) native=linux-aarch64 ;;
*) native= ;;
esac
dyn=${GYR_CONTAINER_DYNAMIC:-}
py=${GYR_CONTAINER_PYTHON:-}

# run_in DIR NAME [ARGS]: the image DIR/NAME natively or in the dynamic container
run_in() {
	_d=$1 _n=$2
	shift 2
	if [ "$host" = "$native" ]; then
		bounded 60 "$_d/$_n" "$@"
	else
		_c=$(printf '%s' "$dyn" | sed "s|{dir}|$_d|g; s|{name}|$_n|g")
		bounded 120 /bin/sh -c "$_c $*"
	fi
}

# can_run HOST: this machine, or a dynamic container for linux-aarch64
can_run() {
	[ "$1" = "$native" ] || { [ "$1" = linux-aarch64 ] && [ -n "$dyn" ]; }
}

for host in macos-aarch64 linux-aarch64; do
	d=$tmp/$host
	mkdir -p "$d"

	# 1. the program that imports
	if ! "$gyr" build --host "$host" --std "$root/std" "$here/libm" -o "$d/libm" >"$d/build" 2>&1; then
		cat "$d/build"
		bad "$host: gyr build of test/hw/host/libm"
	elif ! can_run "$host"; then
		skip "$host: libm: not this machine, and no GYR_CONTAINER_DYNAMIC to run a dynamic image in"
	else
		run_in "$d" libm >"$d/out" 2>&1
		rc=$?
		if [ "$rc" -eq 0 ] && cmp -s "$d/out" "$here/libm.out"; then
			ok "$host: hypot, hypotf and zlib's crc32 through the GOT the loader filled"
		else
			cat "$d/out"
			bad "$host: libm against libm.out (exit $rc)"
		fi
	fi

	# 2. the CRC as a shared library
	case $host in macos-aarch64) lib=libcrc.dylib slib=libstack.dylib ;; *) lib=libcrc.so slib=libstack.so ;; esac
	if ! (cd "$d" && "$gyr" build --lib --host "$host" --std "$root/std" "$root/test/export/crc.gyr" \
		-o "$lib") >"$d/sum" 2>&1; then
		cat "$d/sum"
		bad "$host: gyr build --lib -o $lib"
		continue
	fi
	{ cat "$d/sum"; echo "--- crc.h"; cat "$d/crc.h"; } >"$d/lib.txt"
	exp=$here/expected/$host.lib.txt
	if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$d/lib.txt" "$exp"; then
		cp "$d/lib.txt" "$exp"
		echo "UPDATED $exp"
	fi
	if cmp -s "$d/lib.txt" "$exp"; then
		ok "$host: $lib's summary, crc.h and the image read back are $host.lib.txt"
	else
		diff "$exp" "$d/lib.txt" | head -n 20
		bad "$host: $lib against $host.lib.txt (UPDATE=1 rewrites it)"
	fi
	if ! (cd "$d" && "$gyr" build --lib --host "$host" --std "$root/std" "$here/stack.gyr" -o "$slib") \
		>"$d/ssum" 2>&1; then
		cat "$d/ssum"
		bad "$host: gyr build --lib -o $slib"
		continue
	fi

	# the C programs: the system's compiler for this machine, zig for Linux
	if [ "$host" = macos-aarch64 ]; then
		if [ "$native" != macos-aarch64 ]; then
			skip "$host: not this machine, so no C compiler of its links $lib"
			continue
		fi
		cc_lib() { $CC -std=c11 -Wall -Wextra -Werror -I"$d" -o "$d/$1" "$2" -L"$d" -l"$3" \
			-Wl,-rpath,@executable_path; }
	elif [ "$native" = linux-aarch64 ]; then
		cc_lib() { $CC -std=c11 -Wall -Wextra -Werror -I"$d" -o "$d/$1" "$2" -L"$d" -l"$3" \
			-Wl,-rpath,'$ORIGIN'; }
	elif command -v "$ZIG" >/dev/null 2>&1 && [ -n "$dyn" ]; then
		cc_lib() { "$ZIG" cc -target aarch64-linux-gnu -std=c11 -Wall -Wextra -Werror -I"$d" \
			-o "$d/$1" "$2" -L"$d" -l"$3" -Wl,-rpath,'$ORIGIN'; }
	else
		skip "$host: $lib from C needs zig (ZIG) and GYR_CONTAINER_DYNAMIC here"
		continue
	fi
	if ! cc_lib host "$root/test/export/c/host.c" crc >"$d/cc" 2>&1; then
		cat "$d/cc"
		bad "$host: a C program linked against $lib"
		continue
	fi
	printf 'crc32 "123456789" cbf43926\ncrc32 "" 00000000\ncalls 2, last 00000000\n200 +%% 100 as u8 = 44\nsplit 0x12345678: lo 5678, hi 1234\n100 / 7 = 14\n' >"$d/want"
	run_in "$d" host >"$d/run" 2>&1
	rc=$?
	if [ "$rc" -eq 0 ] && cmp -s "$d/run" "$d/want"; then
		ok "$host: C called every export of $lib"
	else
		diff "$d/want" "$d/run"
		bad "$host: host.c against $lib (exit $rc)"
	fi
	run_in "$d" host 0 >"$d/run" 2>&1
	rc=$?
	if [ "$rc" -eq 129 ] && grep -q '^gyr: trap: div_zero at text+0x[0-9a-f]*$' "$d/run"; then
		ok "$host: a division by zero in $lib ends the process as an image's trap (129)"
	else
		cat "$d/run"
		bad "$host: $lib's trap (exit $rc)"
	fi
	if ! cc_lib stack "$here/stack.c" stack >"$d/cc" 2>&1; then
		cat "$d/cc"
		bad "$host: stack.c linked against $slib"
	else
		run_in "$d" stack >"$d/run" 2>&1
		rc=$?
		if [ "$rc" -eq 0 ] && printf '332833500\n2666646666700000\n5\n' | cmp -s - "$d/run"; then
			ok "$host: $slib's first call reserved its data stack, the second grew it"
		else
			cat "$d/run"
			bad "$host: stack.c against $slib (exit $rc)"
		fi
	fi

	# Python's ctypes: natively on a Mac, in GYR_CONTAINER_PYTHON for Linux
	pyc='import ctypes, sys; l = ctypes.CDLL(sys.argv[1]); l.gyr_crc32.restype = ctypes.c_uint32; print(hex(l.gyr_crc32(b"123456789", 9)))'
	if [ "$host" = "$native" ] && command -v python3 >/dev/null 2>&1; then
		bounded 60 python3 -I -c "$pyc" "$d/$lib" >"$d/py" 2>&1
	elif [ "$host" = linux-aarch64 ] && [ -n "$py" ]; then
		c=$(printf '%s' "$py" | sed "s|{dir}|$d|g")
		bounded 120 /bin/sh -c "$c python3 -I -c '$pyc' /w/$lib" >"$d/py" 2>&1
	else
		skip "$host: Python's ctypes over $lib needs python3 here or GYR_CONTAINER_PYTHON"
		continue
	fi
	if [ "$(cat "$d/py")" = 0xcbf43926 ]; then
		ok "$host: a Python ctypes one-liner called gyr_crc32 in $lib"
	else
		cat "$d/py"
		bad "$host: Python's ctypes over $lib"
	fi
done

# the refusals: a suffix of the other host's, an x86-64 shared library
if (cd "$tmp" && "$gyr" build --lib --host linux-aarch64 --std "$root/std" "$root/test/export/crc.gyr" \
	-o libx.dylib) >"$tmp/out" 2>&1; then
	bad "--lib -o libx.dylib for linux-aarch64 is refused"
elif grep -q "host linux-aarch64's shared library is a .so" "$tmp/out"; then
	ok "--lib -o libx.dylib for linux-aarch64 is refused, by name"
else
	cat "$tmp/out"
	bad "--lib -o libx.dylib's refusal"
fi
if (cd "$tmp" && "$gyr" build --lib --host linux-x86_64 --std "$root/std" "$root/test/export/crc.gyr" \
	-o libx.so) >"$tmp/out" 2>&1; then
	bad "--lib -o libx.so for linux-x86_64 is refused"
elif grep -q 'makes no relocatable objects or shared libraries for Linux yet' "$tmp/out"; then
	ok "--lib -o libx.so for linux-x86_64 is refused, by name"
else
	cat "$tmp/out"
	bad "--lib -o libx.so for linux-x86_64's refusal"
fi

# structs by value across the C ABI (docs/cabi.md §4.2): test/hw/host/hfa.c
# as libhfa.dylib beside the image, called from test/hw/host/hfa
if [ "$native" != macos-aarch64 ]; then
	skip "hfa: structs by value through the C ABI: the Mac's (macos-aarch64, natively)"
elif ! $CC -std=c11 -Wall -Wextra -Werror -shared -o "$tmp/libhfa.dylib" "$here/hfa.c" >"$tmp/cc" 2>&1; then
	cat "$tmp/cc"
	bad "hfa: $CC of test/hw/host/hfa.c"
elif ! "$gyr" build --host macos-aarch64 --std "$root/std" "$here/hfa" -o "$tmp/hfa" >"$tmp/build" 2>&1; then
	cat "$tmp/build"
	bad "hfa: gyr build of test/hw/host/hfa"
else
	bounded 60 "$tmp/hfa" >"$tmp/out" 2>&1
	rc=$?
	if [ "$rc" -eq 0 ] && cmp -s "$tmp/out" "$here/hfa.out"; then
		ok "hfa: HFAs of floats and doubles in v registers both ways (to C and to #[c_callback] fns), 24 bytes by reference and through x8, 16 in x registers, an HFA spilled"
	else
		diff "$here/hfa.out" "$tmp/out" | head -n 20
		bad "hfa: test/hw/host/hfa against hfa.out (exit $rc)"
	fi
fi

echo "hw host: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
