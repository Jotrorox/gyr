#!/bin/sh
# The Phase 1 and 2 corpus on the RV32 backend (docs/rv32.md §13, Phase 3
# task 48's Done line: "every Phase 1 and 2 test that is not AVR- or
# ARM-specific runs in the RV32 simulator with the same expected output,
# in the full, E and no-A configurations; the write hook is silent").
#
# CONFIG names one of the three test parts (docs/manifest.md §24.4):
#   full  rv32full  RV32IMAC with Zba/Zbb/Zbs/Zbkb, Xh3irq, Hazard3's cycles
#   noa   rv32noa   RV32IMC: Atomic<T> with interrupts masked, the C3's cycles
#   e     rv32e     RV32EC: 16 registers, no M, 16 KB of flash, 2 KB of RAM
#   c3    esp32c3   the ESP32-C3 itself (Phase 3 task 56, docs/rv32.md §13):
#                   RV32IMC, its interrupt matrix, flash data in drom; the
#                   programs on another part's pins or HAL counted by reason
#
# Two halves:
#
# 1. Every program of the golden suite whose first line is `// mote:
#    check`, `ir`, `size`, `build`, `stack` or `timing`, without error
#    annotations and whose golden does not expect a failure, is built for
#    the part (`mote build --sim --asm`: every instruction encoded is
#    decoded again by the simulator's decoder, and the listing prints it)
#    and run on the simulator for 20 ms of the part's clock with the write
#    hook's side table, --profile and --xip: every function measured must
#    take what mote timing computes (exact, or within best..worst) and,
#    with the cache's misses, at most its worst case and its XIP miss cost;
#    a simulator error, a fault or a write-hook hit fails it. Programs not
#    built are counted by reason, none silently: the front end's refusals
#    (the program names an AVR part's registers or HAL, or uses what the
#    part does not have), the IR's, programs without fn main, programs
#    refused for an interrupt they enable and do not bind, programs too
#    large for the part (the E part's 16 KB and 2 KB), and each thing the
#    RV32 backend refuses (`… is not supported by the RV32 backend`: the
#    Cortex-M private peripheral bus, the boot ROM, core blocks, …).
#
# 2. test/cm_corpus.sh on the part: every simulator golden case of the
#    suite that is not AVR-specific, with the AVR's expectations.
#
# usage: test/rv_corpus.sh MOTE ROOT full|noa|e|c3

set -u
mote=$1
root=$2
case ${3:-full} in
full) part=rv32full ;;
noa) part=rv32noa ;;
e) part=rv32e ;;
c3) part=esp32c3 ;;
*) echo "usage: test/rv_corpus.sh MOTE ROOT full|noa|e|c3" >&2; exit 2 ;;
esac
until=20ms
fail=0
host=0
ran=0
library=0
refused=0
enables=0
exact=0
differ=0
inrange=0
outside=0
xwithin=0
xover=0
xclean=0
xmissed=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/rv_corpus.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
reasons=$tmp/reasons
: >"$reasons"
cd "$root/test" || exit 2

# The reason a program is not built, from its first error: the patterns
# are tried in order (grep -E), the first that matches names it.
classify() {
	first=$(printf '%s\n' "$1" | grep -m 1 'error:' | sed 's/^.*error: //')
	while IFS= read -r rule; do
		why=${rule%%:::*}
		pat=${rule#*:::}
		if printf '%s\n' "$first" | grep -qE "$pat"; then
			echo "$why"
			return
		fi
	done <<EOF
front end: another part's registers, pins, vectors or HAL (an AVR part's):::(is not defined|is not an interrupt vector|is written for the|loads two device manifests|no device manifest|unknown|undefined|has no (constant|function|type|item|field|module))
front end: the part's capability set (CAPS) or tier:::(CAPS|capabilit|tier|datastacks|requires|waker of the full executor|second-stage loader)
front end: the priority executors (docs/rv32.md §10):::(executor\(priority|software interrupt for the|belongs to the full executor)
front end: a clock the part's PLL does not make:::PLL_SYS
front end: a program construct's engine the part has no files for (the C3's rmt):::needs engine
front end: [security] mpu = "guard" on a part without PROTECT:::no memory protection unit
front end: C objects for another ISA:::an object for machine
front end: a core block the part does not have:::names no core block
front end: another part's I/O space:::outside the I/O memory
front end: the micronucleus bootloader or an AVR-only feature:::(micronucleus|eeprom|mapped|AVR)
too large for the $part:::(more than|do(es)? not fit|exceeds|too large|overflow)
the cpu engine (program construct) knows AVR and Thumb only:::cpu engine
RV32 backend: the Cortex-M private peripheral bus:::private peripheral bus
RV32 backend: a boot ROM call:::boot ROM
RV32 backend: core blocks:::core blocks
RV32 backend, other:::not supported by the RV32 backend
EOF
	echo "front end, other: $first"
}

# A host program (docs/host.md §1: --host on its first line, or [target]
# host in its project's mote.toml, beside it or above its src/) is no
# part's program: it runs natively, in test/host_corpus.sh.
host_program() {
	case $1 in *' --host '*) return 0 ;; esac
	t=$2/mote.toml
	[ -f "$t" ] || t=${2%/src}/mote.toml
	[ -f "$t" ] && grep -q '^host *=' "$t"
}

for f in $(find . -name '*.mt' | sort); do
	first=$(head -n 1 "$f")
	case $first in
	'// mote: check'* | '// mote: ir'* | '// mote: size'* | '// mote: build'* | \
	'// mote: stack'* | '// mote: timing'*) ;;
	*) continue ;;
	esac
	grep -q 'error@' "$f" && continue
	exp=${f%.mt}.expected
	if [ -f "$exp" ] && [ "$(tail -n 1 "$exp")" != '--- exit 0' ]; then
		continue
	fi
	if host_program "$first " "${f%/*}"; then
		host=$((host + 1))
		continue
	fi
	args=$(printf '%s\n' "$first" | awk '{
		for (i = 3; i <= NF; i++)
			if ($i == "--std" && i < NF) { printf "%s %s ", $i, $(i + 1); i++ }
	}')
	dir=${f%/*}
	base=${f##*/}
	# shellcheck disable=SC2086
	ir=$(cd "$dir" && "$mote" ir $args --target "$part" "$base" 2>&1)
	rc=$?
	if [ "$rc" -ne 0 ]; then
		if printf '%s\n' "$ir" | grep -q 'is not supported by the Phase 1'; then
			refused=$((refused + 1))
		else
			classify "$ir" >>"$reasons"
		fi
		continue
	fi
	# (grep reads it all: -q would stop early, and printf write into a
	# closed pipe on a long IR)
	if ! printf '%s\n' "$ir" | grep '^fn .*) .*\(main\|start\)\( \|$\)\|^fn .*) main\|^task .*, main$' >/dev/null; then
		library=$((library + 1))
		continue
	fi
	# shellcheck disable=SC2086
	out=$(cd "$dir" && "$mote" build $args --target "$part" --sim --asm "$base" 2>&1)
	rc=$?
	if [ "$rc" -eq 1 ] && ! printf '%s\n' "$out" | grep ': error: ' | grep -qv 'this write may enable the'; then
		enables=$((enables + 1))   # it enables an interrupt it does not bind (docs/rv32.md §4)
		continue
	fi
	if [ "$rc" -eq 1 ] && printf '%s\n' "$out" | grep -q 'error: '; then
		why=$(classify "$out")
		case $why in
		'front end, other'* | 'RV32 backend, other')
			echo "FAIL build $f: $why"
			printf '%s\n' "$out" | head -n 5 | sed 's/^/      /'
			fail=$((fail + 1)) ;;
		*) echo "$why" >>"$reasons" ;;
		esac
		continue
	fi
	if [ "$rc" -ne 0 ]; then
		echo "FAIL build $f (exit $rc)"
		printf '%s\n' "$out" | head -n 5 | sed 's/^/      /'
		fail=$((fail + 1))
		continue
	fi
	if printf '%s\n' "$out" | grep -q '<unknown>'; then
		echo "FAIL listing $f: an instruction does not disassemble"
		fail=$((fail + 1))
		continue
	fi
	# A project that links a vendor's mask-ROM symbol files ([c] symbols,
	# docs/link.md §11) calls code in the part's ROM: on the ESP32-C3 the
	# simulator loads it (its manifest's MASK_ROM, docs/sim_esp.md §14);
	# the test parts have none, so there it is built, not run (its
	# project's mote.toml: beside it, or above its src/).
	toml=$dir/mote.toml
	[ -f "$toml" ] || toml=${dir%/src}/mote.toml
	if [ "$part" != esp32c3 ] && [ -f "$toml" ] && grep -q '^symbols *=' "$toml"; then
		echo "built, not run: calls a mask ROM, which the $part does not have" >>"$reasons"
		continue
	fi
	# shellcheck disable=SC2086
	out=$(cd "$dir" && "$mote" sim $args --target "$part" --until "$until" --profile --xip "$base" 2>&1)
	rc=$?
	ran=$((ran + 1))
	# timing    N exact as computed, D differ; R data-dependent within their range, O outside
	set -- $(printf '%s\n' "$out" | awk '$1 == "timing" { print $2, $6, $8, $14 }')
	nt=$#
	if [ "$nt" -eq 4 ]; then
		exact=$((exact + $1))
		differ=$((differ + $2))
		inrange=$((inrange + $3))
		outside=$((outside + $4))
	fi
	# xip       N bounded within worst + XIP miss cost, O over; R in SRAM without a miss, M with one
	xl=$(printf '%s\n' "$out" | awk '$1 == "xip" { print $2, $10, $12, $18 }')
	if [ -n "$xl" ]; then
		set -- $xl
		xwithin=$((xwithin + $1))
		xover=$((xover + $2))
		xclean=$((xclean + $3))
		xmissed=$((xmissed + $4))
	fi
	if printf '%s\n' "$out" | grep -q 'error: .*SYSTEM: a CPU clock the model does not have'; then
		# [target] clock in the case's mote.toml (an AVR's): the ESP32-C3's
		# clock_init makes 80 or 160 MHz only (docs/sim_esp.md §3)
		echo "a [target] clock the part's PLL does not make" >>"$reasons"
		continue
	fi
	if printf '%s\n' "$out" | grep -q '^fault .* from 0x6000e[0-9a-f]\{3\}, which is in no region\|^fault .* from 0x60031[0-9a-f]\{3\}, which is in no region'; then
		# the radio's own blobs (Espressif's libphy.a and libbtbb.a, not
		# the stub PHY) program RF and BLE-core registers no model has
		# (docs/blob_osi.md §9, docs/beacon.md §4)
		echo "ran up to the radio's registers (libphy.a, libbtbb.a), which no model has" >>"$reasons"
		continue
	fi
	if [ "$rc" -ne 0 ] || [ "$nt" -ne 4 ] || printf '%s\n' "$out" | grep -q '^fault\|lockup\|error:\|write hook'; then
		echo "FAIL sim $f (exit $rc)"
		printf '%s\n' "$out" | grep -v '^\(time\|core\|stack\|clocks\|timer\|profile\) \| 0x' | head -n 8 |
			sed 's/^/      /'
		fail=$((fail + 1))
	fi
done
# The raw binary is the HEX image's bytes, loaded at RISCV.boot (docs/rv32.md
# §2): the two run alike. On the ESP32-C3 the .bin is the application
# image, booted as the second stage leaves it (docs/sim_esp.md §12).
blink=thumb/blink/blink.mt
[ "$part" = esp32c3 ] && blink=esp/sim/blink.mt
if "$mote" build --target "$part" -o "$tmp/blink.bin" $blink >/dev/null &&
	"$mote" build --target "$part" -o "$tmp/blink.hex" $blink >/dev/null; then
	a=$("$mote" sim --target "$part" --until 1ms "$tmp/blink.bin" 2>&1)
	b=$("$mote" sim --target "$part" --until 1ms "$tmp/blink.hex" 2>&1)
	if [ "$a" != "$b" ] || [ ! -f "$tmp/blink.fmt" ]; then
		echo "FAIL the raw binary of $blink runs unlike its HEX image"
		fail=$((fail + 1))
	fi
else
	echo "FAIL $blink does not build as .bin and .hex"
	fail=$((fail + 1))
fi
echo "rv_corpus: timing: $exact exact functions measured equal to mote timing, $differ differ;" \
	"$inrange data-dependent ones within their best..worst, $outside outside"
[ "$differ" -eq 0 ] && [ "$outside" -eq 0 ] || fail=$((fail + 1))
echo "rv_corpus: xip: $xwithin functions in flash within worst + XIP miss cost with the cache's misses," \
	"$xover over; $xclean wholly in SRAM without a miss, $xmissed with one"
[ "$xover" -eq 0 ] && [ "$xmissed" -eq 0 ] || fail=$((fail + 1))
echo "rv_corpus: $ran programs built and run on the $part, $fail failed; not built: $library without fn main," \
	"$refused refused by the IR, $enables for an interrupt they enable and do not bind," \
	"$host host programs (test/host_corpus.sh), and by reason:"
sort "$reasons" | uniq -c | sed 's/^ */      /'
sh "$root/test/cm_corpus.sh" "$mote" "$root" "$part" || fail=$((fail + 1))
[ "$fail" -eq 0 ]
