#!/bin/sh
# Every program of the golden suite that the front end and the IR accept
# for the RP2040 and that has a `fn main` is built by the Thumb backend
# and run in the Cortex-M simulator (docs/thumb.md §13): `mote build
# --target rp2040 --sim --asm` (every instruction encoded is decoded again
# with cm_decode, and the listing disassembles it), then `mote sim PROG.mt
# --target rp2040 --until 20ms` with the write hook's side table of the
# build. A case is a `.mt` file whose first line is `// mote: check`,
# `ir`, `size`, `build`, `stack` or `timing`, without error annotations
# and whose golden does not expect a failure; its directive's --std is
# kept, its --target replaced. Fails on a backend error or crash for a
# program the IR accepted, on a simulator error, a write-hook hit or a
# fault in the run. Programs the front end refuses for the RP2040 (most
# use an AVR part's registers or HAL), programs the IR refuses and
# programs without fn main are counted, not run. A program with priority
# executors (docs/exec.md §15) has its watermark compared with mote
# stack's bound, which adds the deepest entry of each priority.
#
# With PART (rp2350) the same for that part (docs/thumb.md §13), its runs
# 20 ms of the RP2040's 125 MHz cycles (the pin timeline of a PIO
# program fills at the faster clock).
#
# Each run has the XIP cache's misses on (docs/stack.md §10.2): with
# --profile --xip every function in flash must take at most its worst
# case and its XIP miss cost, and every function wholly in SRAM no miss;
# the last lines add those up too.
#
# usage: test/thumb_corpus.sh MOTE ROOT [PART]

set -u
mote=$1
root=$2
part=${3:-rp2040}
until=20ms
[ "$part" = rp2040 ] || until=2500000cycles
fail=0
host=0
ran=0
frontend=0
refused=0
library=0
enables=0
exact=0
differ=0
inrange=0
outside=0
prio=0
xwithin=0
xover=0
xclean=0
xmissed=0
cd "$root/test" || exit 2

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
			frontend=$((frontend + 1))
		fi
		continue
	fi
	if ! printf '%s\n' "$ir" | grep -q '^fn .*) .*\(main\|start\)\( \|$\)\|^fn .*) main\|^task .*, main$'; then
		library=$((library + 1))
		continue
	fi
	# shellcheck disable=SC2086
	out=$(cd "$dir" && "$mote" build $args --target "$part" --sim --asm "$base" 2>&1)
	rc=$?
	if [ "$rc" -eq 1 ] && ! printf '%s\n' "$out" | grep ': error: ' | grep -qv 'this write may enable the'; then
		enables=$((enables + 1))   # it enables an interrupt it does not bind (docs/thumb.md §4)
		continue
	fi
	if [ "$rc" -ne 0 ]; then
		echo "FAIL build $f (exit $rc)"
		printf '%s\n' "$out" | head -n 5 | sed 's/^/      /'
		fail=$((fail + 1))
		continue
	fi
	if printf '%s\n' "$out" | grep -q '<UNDEFINED>'; then
		echo "FAIL listing $f: an instruction does not disassemble"
		fail=$((fail + 1))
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
	# A program with priority executors (docs/stack.md §10.3): its
	# watermark against mote stack's bound, which adds one entry per
	# priority, counted and checked here.
	if printf '%s\n' "$ir" | grep -q '^task .*, executor \(high\|mid\)'; then
		pw=$(printf '%s\n' "$out" | awk '$1 == "stack" && $2 == "core" && $3 == "0:" { print $4 }')
		pb=$(printf '%s\n' "$out" | awk '$1 == "bound" && $2 == "stack" { print $3 }')
		prio=$((prio + 1))
		if [ -z "$pw" ] || [ -z "$pb" ] || [ "$pw" -gt "$pb" ]; then
			echo "FAIL stack $f: the watermark ${pw:-?} bytes against mote stack's ${pb:-?}"
			fail=$((fail + 1))
		fi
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
	if [ "$rc" -ne 0 ] || [ "$nt" -ne 4 ] || printf '%s\n' "$out" | grep -q '^fault\|lockup\|error:'; then
		echo "FAIL sim $f (exit $rc)"
		printf '%s\n' "$out" | grep -v '^\(time\|core\|stack\|clocks\|timer\) ' | head -n 8 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
done
# The raw binary is the HEX image's bytes, loaded at CORTEX.vectors
# (docs/thumb.md §2): the two run alike.
tmp=$(mktemp -d "${TMPDIR:-/tmp}/thumb_corpus.XXXXXX")
if "$mote" build --target "$part" -o "$tmp/blink.bin" thumb/blink/blink.mt >/dev/null &&
	"$mote" build --target "$part" -o "$tmp/blink.hex" thumb/blink/blink.mt >/dev/null; then
	a=$("$mote" sim --target "$part" --until 1ms "$tmp/blink.bin" 2>&1)
	b=$("$mote" sim --target "$part" --until 1ms "$tmp/blink.hex" 2>&1)
	if [ "$a" != "$b" ] || [ ! -f "$tmp/blink.fmt" ]; then
		echo "FAIL the raw binary of thumb/blink runs unlike its HEX image"
		fail=$((fail + 1))
	fi
else
	echo "FAIL thumb/blink does not build as .bin and .hex"
	fail=$((fail + 1))
fi
rm -rf "$tmp"
echo "thumb_corpus: timing: $exact exact functions measured equal to mote timing, $differ differ;" \
	"$inrange data-dependent ones within their best..worst, $outside outside"
[ "$differ" -eq 0 ] && [ "$outside" -eq 0 ] || fail=$((fail + 1))
echo "thumb_corpus: $prio programs with priority executors, each watermark within mote stack's bound"
echo "thumb_corpus: xip: $xwithin functions in flash within worst + XIP miss cost with the cache's misses," \
	"$xover over; $xclean wholly in SRAM without a miss, $xmissed with one"
[ "$xover" -eq 0 ] && [ "$xmissed" -eq 0 ] || fail=$((fail + 1))
echo "thumb_corpus: $ran programs built and run, $frontend refused by the front end for the $part, $refused by the IR, $library without fn main, $enables refused for an interrupt they enable and do not bind, $host host programs (test/host_corpus.sh), $fail failed"
[ "$fail" -eq 0 ]
