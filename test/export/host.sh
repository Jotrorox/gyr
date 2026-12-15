#!/bin/sh
# gyr build --lib for the AArch64 hosts (docs/export.md §10.4): crc.gyr's
# exports as a Mach-O MH_OBJECT for macos-aarch64 and an ELF64 ET_REL for
# linux-aarch64, the summary and the header against
# test/export/expected/HOST.lib.txt (UPDATE=1 rewrites them); then, for the
# host that is this machine, the object linked by the system's C compiler
# (CC, default cc) into test/export/c/host.c and run: the CRC-32 of
# "123456789", the calls, a u8, a struct by value, and a failed check that
# ends the process with the image's trap. The refusals: an x86-64 host, and
# an -o that names no object.
#
#   sh test/export/host.sh GYR ROOT

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$PWD/$root ;; esac
CC=${CC:-cc}
fail=0
pass=0
ok() { pass=$((pass + 1)); echo "ok    $1"; }
bad() { fail=$((fail + 1)); echo "FAIL  $1"; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-exphost.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case $(uname -s)-$(uname -m) in
Darwin-arm64) native=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) native=linux-aarch64 ;;
*) native= ;;
esac

for host in macos-aarch64 linux-aarch64; do
	mkdir -p "$tmp/$host"
	if ! (cd "$tmp/$host" && "$gyr" build --lib --host "$host" --std "$root/std" \
		"$root/test/export/crc.gyr" -o crc.o) >"$tmp/$host/sum" 2>&1; then
		cat "$tmp/$host/sum"
		bad "$host: gyr build --lib"
		continue
	fi
	{ cat "$tmp/$host/sum"; echo "--- crc.h"; cat "$tmp/$host/crc.h"; } >"$tmp/$host.lib.txt"
	exp=$root/test/export/expected/$host.lib.txt
	if [ "${UPDATE:-}" = 1 ] && ! cmp -s "$tmp/$host.lib.txt" "$exp"; then
		cp "$tmp/$host.lib.txt" "$exp"
		echo "UPDATED $exp"
	fi
	if cmp -s "$tmp/$host.lib.txt" "$exp"; then
		ok "$host: the summary and crc.h are $host.lib.txt"
	else
		diff "$exp" "$tmp/$host.lib.txt" | head -n 20
		bad "$host: the summary and crc.h against $host.lib.txt (UPDATE=1 rewrites it)"
	fi
	# Check the section and nonzero offset of a reference beyond the CRC table.
	if [ "$host" = linux-aarch64 ] && command -v readelf >/dev/null 2>&1; then
		readelf -Wr "$tmp/$host/crc.o" >"$tmp/relocs" &&
			grep -Eq 'R_AARCH64_ADD_ABS_LO12_NC .*\.rodata \+ (0x)?0*[1-9a-fA-F]' "$tmp/relocs" ||
			bad "$host: missing relocation into .rodata past the table"
	fi
	if [ "$host" != "$native" ]; then
		echo "skip  $host: not this machine, so no C compiler of its links the object"
		continue
	fi
	if ! $CC -std=c11 -Wall -Wextra -Werror -o "$tmp/$host/host" -I"$tmp/$host" \
		"$root/test/export/c/host.c" "$tmp/$host/crc.o" >"$tmp/cc" 2>&1; then
		cat "$tmp/cc"
		bad "$host: $CC links crc.o into host.c"
		continue
	fi
	"$tmp/$host/host" >"$tmp/run" 2>&1
	rc=$?
	printf 'crc32 "123456789" cbf43926\ncrc32 "" 00000000\ncalls 2, last 00000000\n200 +%% 100 as u8 = 44\nsplit 0x12345678: lo 5678, hi 1234\n100 / 7 = 14\n' >"$tmp/want"
	if [ "$rc" -eq 0 ] && cmp -s "$tmp/run" "$tmp/want"; then
		ok "$host: $CC linked crc.o; C called every export"
	else
		diff "$tmp/want" "$tmp/run"
		bad "$host: host.c against crc.o (exit $rc)"
	fi
	"$tmp/$host/host" 0 >"$tmp/run" 2>&1
	rc=$?
	if [ "$rc" -eq 129 ] && grep -q '^gyr: trap: div_zero at text+0x[0-9a-f]*$' "$tmp/run"; then
		ok "$host: a division by zero in the library ends the process as an image's trap (129)"
	else
		cat "$tmp/run"
		bad "$host: the library's trap (exit $rc)"
	fi
done

if (cd "$tmp" && "$gyr" build --lib --host linux-x86_64 --std "$root/std" "$root/test/export/crc.gyr" \
	-o x.o) >"$tmp/out" 2>&1; then
	bad "--lib for linux-x86_64 is refused"
elif grep -q 'the x86-64 backend makes no relocatable objects or shared libraries for Linux yet' "$tmp/out"; then
	ok "--lib for linux-x86_64 is refused, by name"
else
	cat "$tmp/out"
	bad "--lib for linux-x86_64's refusal"
fi
if (cd "$tmp" && "$gyr" build --lib --host macos-aarch64 --std "$root/std" "$root/test/export/crc.gyr" \
	-o libcrc.a) >"$tmp/out" 2>&1; then
	bad "--lib for a host refuses an archive"
elif grep -q 'for a host, -o names an object (NAME.o)' "$tmp/out"; then
	ok "--lib for a host refuses an archive, by name"
else
	cat "$tmp/out"
	bad "--lib for a host's refusal of an archive"
fi

echo "export host: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
