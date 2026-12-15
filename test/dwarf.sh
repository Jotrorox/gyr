#!/bin/sh
# The ELF files gyr build writes, read by GNU binutils (docs/debug.md
# §10): the plan's golden is readelf --debug-dump=line on the output,
# every function's lines in the right order. For each program below on its
# part (the ATtiny85, the ATmega328P, the RP2040, the RP2350, the gate
# rehearsal and the gate, the ws2812 example), the decoded line table (readelf -W
# --debug-dump=decodedline, part of the dump's `line` family) is compared
# with test/debug/readelf/NAME.txt. Binutils versions differ in the
# dump's layout (columns such as View came and went), so the comparison is
# on rows normalised to what every version prints: "CU file" per unit and
# "file line address" per row ("-" for a sequence's end). The expected
# files were made with arm-none-eabi-readelf 2.47 (UPDATE=1 rewrites them;
# read the diff). readelf's other dumps of the same files — the raw line
# programs, info, frames, aranges, rnglists, the headers, sections,
# segments and symbols — must come without a warning, and objdump -d -l
# (on the Arm files) must name a source line before each function's
# first instruction.
#
# readelf: $READELF, else readelf, else arm-none-eabi-readelf (which reads
# the AVR files' DWARF too); without one the test is skipped (exit 0) —
# test/debug's goldens check the same tables with gyr's own reader.
#
# usage: test/dwarf.sh GYR ROOT
# env: REQUIRE_READELF=1  no readelf is a failure (CI's debuggers job)

set -u
gyr=$1
root=$(cd "$2" && pwd)
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
re=${READELF:-}
if [ -z "$re" ]; then
	for c in readelf arm-none-eabi-readelf; do
		command -v "$c" >/dev/null 2>&1 && { re=$c; break; }
	done
fi
if [ -z "$re" ]; then
	echo "dwarf.sh: no readelf (READELF, readelf or arm-none-eabi-readelf): skipped"
	[ "${REQUIRE_READELF:-0}" = 1 ] && exit 1
	exit 0
fi
od=${OBJDUMP:-}
if [ -z "$od" ]; then
	for c in arm-none-eabi-objdump; do
		command -v "$c" >/dev/null 2>&1 && { od=$c; break; }
	done
fi
exp=$root/test/debug/readelf
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-dwarf.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0

# norm FILE.elf: the normalised decoded line table
norm() {
	"$re" -W --debug-dump=decodedline "$1" 2>&1 | awk '
		/^CU: / { p = $2; sub(/:$/, "", p); n = split(p, s, "/"); print "CU " s[n]; next }
		NF >= 3 && $3 ~ /^0x[0-9a-f]+$/ && ($2 ~ /^[0-9]+$/ || $2 == "-") { print $1, $2, $3 }'
}

# check NAME PART DIR ARGS...: builds ARGS in DIR for PART, compares, checks
check() {
	name=$1 part=$2 dir=$3
	shift 3
	if ! (cd "$dir" && "$gyr" build "$@" --target "$part" -o "$tmp/$name.hex") >"$tmp/$name.build" 2>&1; then
		echo "dwarf.sh: gyr build $* --target $part failed:"
		cat "$tmp/$name.build"
		fail=1
		return
	fi
	elf=$tmp/$name.elf
	(cd "$dir" && norm "$elf") >"$tmp/$name.txt"
	if [ "${UPDATE:-0}" = 1 ]; then
		mkdir -p "$exp"
		cmp -s "$tmp/$name.txt" "$exp/$name.txt" || { cp "$tmp/$name.txt" "$exp/$name.txt"; echo "UPDATED $name"; }
	elif ! cmp -s "$tmp/$name.txt" "$exp/$name.txt"; then
		echo "dwarf.sh: readelf's line table of $name differs from test/debug/readelf/$name.txt:"
		diff "$exp/$name.txt" "$tmp/$name.txt" | head -20
		fail=1
	fi
	[ -s "$tmp/$name.txt" ] || { echo "dwarf.sh: $name: readelf printed no line rows"; fail=1; }
	for d in rawline info frames aranges Ranges; do
		"$re" -W --debug-dump=$d "$elf" >"$tmp/$name.$d" 2>&1
	done
	"$re" -W -h -S -l -s "$elf" >"$tmp/$name.headers" 2>&1
	pat='warning:\|error:\|corrupt\|bad value\|unsupported'
	if grep -il "$pat" "$tmp/$name".* | grep -v '\.build$\|\.txt$\|\.hex$' >"$tmp/bad"; then
		echo "dwarf.sh: readelf warns about $name:"
		grep -i "$pat" $(cat "$tmp/bad") | head -10
		fail=1
	fi
	grep -q 'DW_TAG_subprogram' "$tmp/$name.info" || { echo "dwarf.sh: $name: no subprogram in readelf's info dump"; fail=1; }
	grep -q '\.debug_line' "$tmp/$name.headers" || { echo "dwarf.sh: $name: no .debug_line section"; fail=1; }
	# objdump -d -l: a source line named before each function's first instruction
	if [ -n "$od" ] && [ "$part" != attiny85 ] && [ "$part" != atmega328p ]; then
		"$od" -d -l "$elf" >"$tmp/$name.objdump" 2>&1
		awk '
			/^[0-9a-f]+ <.*>:$/ { fn = $2; want = 1; next }
			want && /\.gyr:[0-9]+/ { want = 0; ok[fn] = 1; next }
			want && /^ *[0-9a-f]+:\t/ { want = 0; if (!(fn in ok)) miss[fn] = 1 }
			END { for (f in miss) print f }' "$tmp/$name.objdump" | sort >"$tmp/$name.nolines"
		# the parts gyr writes without a source: vectors, startup, runtime, the second stage
		grep -v '^<\(__[a-z0-9_]*\|hal\.devices\.[a-z0-9]*\.clock_init\)>:$' "$tmp/$name.nolines" >"$tmp/$name.miss"
		if [ -s "$tmp/$name.miss" ]; then
			echo "dwarf.sh: objdump -d -l names no source line for these functions of $name:"
			cat "$tmp/$name.miss"
			fail=1
		fi
		grep -i "can't\|warning" "$tmp/$name.objdump" | head -3 | sed "s/^/dwarf.sh: $name: objdump: /"
	fi
}

for p in attiny85 atmega328p rp2040 rp2350; do
	check "dump_$p" "$p" "$root/test/debug" "dump_$p.gyr"
done
# code in SRAM (docs/thumb.md §15): .ramtext loads at its image in flash
# and runs in SRAM, a program header whose LMA is not its VMA
for p in rp2040 rp2350; do
	check "dump_ram_$p" "$p" "$root/test/debug" "dump_ram_$p.gyr"
	"$re" -W -l "$tmp/dump_ram_$p.elf" 2>/dev/null | awk '$1 == "LOAD" && $3 ~ /^0x2/ && $4 ~ /^0x1/ && / E / { n++ } END { exit n != 1 }' ||
		{ echo "dwarf.sh: dump_ram_$p: no executable segment run in SRAM and loaded from flash"; fail=1; }
done
# the Phase 2 gate's rehearsal, and the gate: the ws2812 driver's two-core
# example (docs/hw.md §14), core 1's program and the driver among its units
check gate_rp2350 rp2350 "$root/test" rp2040/gate
check gate_rp2040 rp2040 "$root/test" rp2040/gate
check ws2812_rp2350 rp2350 "$root/std/drivers/ws2812/examples" two_cores.gyr
check ws2812_rp2040 rp2040 "$root/std/drivers/ws2812/examples" two_cores.gyr

[ "$fail" = 0 ] && echo "dwarf.sh: $re reads every line table as expected"
exit "$fail"
