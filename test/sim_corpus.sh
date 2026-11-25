#!/bin/sh
# Every program of the golden suite that the IR accepts and that has a
# `fn main` is built by the AVR backend and run in the simulator
# (docs/avr.md §13): `mote sim PROG.mt --until 20ms`, with the write
# hook's side table of the build (docs/avr.md §9). A case is a `.mt` file
# whose first line is `// mote: check`, `ir`, `size` or `build`, without
# error annotations; its directive's --std and --target are kept. Fails on
# any backend error for a program the IR accepted, any simulator error and
# any write-hook hit (both make `mote sim` exit 1 with an error), and on a
# crash. Each run also checks the build's stack and timing analysis
# (docs/stack.md §6): the watermark within mote stack's bound, and with
# --profile every function's measured cycles within mote timing's
# best..worst, equal for the exact ones; the totals are printed, and any
# difference is an error, so the script fails. Programs the IR refuses ("... is not supported by the Phase 1 IR",
# the async lowering's refusals, a #[checkfree] refusal) are counted as
# refused, as in test/ir_corpus.sh, and programs without fn main (library
# mode) are not programs, nor are cases whose golden expects a failure
# (their .expected ends in a non-zero exit: the backend's own error cases,
# test/avr/err_*). Programs with `async fn main` run on the micro
# executor (docs/exec.md) like any other; there is no skip.
#
# usage: test/sim_corpus.sh MOTE ROOT

set -u
mote=$1
root=$2
fail=0
host=0
ran=0
refused=0
library=0
nasync=0
other=0
exact=0
differ=0
inrange=0
outside=0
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
	# Keep --std DIR and --target NAME from the directive.
	args=$(printf '%s\n' "$first" | awk '{
		for (i = 3; i <= NF; i++)
			if (($i == "--std" || $i == "--target") && i < NF) { printf "%s %s ", $i, $(i + 1); i++ }
	}')
	# The simulator models the ATtiny85 only (docs/sim.md §2): a case
	# checked for another part is no program of this corpus.
	case " $args" in
	*" --target "*) case " $args" in *" --target attiny85 "*) ;; *) other=$((other + 1)); continue ;; esac ;;
	esac
	dir=${f%/*}
	base=${f##*/}
	# shellcheck disable=SC2086
	ir=$(cd "$dir" && "$mote" ir $args "$base" 2>&1)
	rc=$?
	if [ "$rc" -ne 0 ]; then
		if printf '%s\n' "$ir" | grep ': error: ' | grep -v 'is not supported by the Phase 1 IR' |
			grep -v 'is not supported by the Phase 1 async lowering' |
			grep -v ': error: #\[checkfree\] fn ' >/dev/null; then
			:  # the front end refused it: not a case of this corpus
		else
			refused=$((refused + 1))
		fi
		continue
	fi
	# A program: fn main, or async fn main (task 0), which mote sim runs on
	# the micro executor of its target (attiny85 when none is named).
	if ! printf '%s\n' "$ir" | grep -q '^fn .*) .*\(main\|start\)\( \|$\)\|^fn .*) main\|^task .*, main$'; then
		library=$((library + 1))
		continue
	fi
	# a program that names a mask ROM's symbols ([c] symbols: the ESP32-C3's
	# BLE controller, docs/blob_osi.md §9) calls code the simulator does not
	# have
	# (its project's mote.toml: beside it, or above its src/)
	toml=$dir/mote.toml
	[ -f "$toml" ] || toml=${dir%/src}/mote.toml
	if [ -f "$toml" ] && grep -q '^symbols *=' "$toml"; then
		other=$((other + 1))
		continue
	fi
	# shellcheck disable=SC2086
	async=0
	printf '%s\n' "$ir" | grep -q '^task .*, main$' && async=$((async + 1))
	nasync=$((nasync + async))
	out=$(cd "$dir" && "$mote" sim $args --until 20ms --profile "$base" 2>&1)
	rc=$?
	# a part of another architecture (its mote.toml's device): no AVR program
	# (or a program on the C boundary, which an AVR part does not link: docs/cabi.md §9;
	# or what the RV32 backend does not build yet on an ESP part, docs/rv32.md §10)
	if printf '%s\n' "$out" | grep -q 'the AVR backend generates code for\|are the AVR simulator\|links no C: the linker reads\|not supported by the RV32 backend yet\|serves interrupts on an "xh3irq" controller only'; then
		other=$((other + 1))
		continue
	fi
	# timing    N exact as computed, D differ; R data-dependent within their range, O outside
	set -- $(printf '%s\n' "$out" | awk '$1 == "timing" { print $2, $6, $8, $14 }')
	if [ $# -eq 4 ]; then
		exact=$((exact + $1))
		differ=$((differ + $2))
		inrange=$((inrange + $3))
		outside=$((outside + $4))
	fi
	if [ "$rc" -ne 0 ] || [ $# -ne 4 ] || printf '%s\n' "$out" | grep -q 'error:'; then
		echo "FAIL $f (exit $rc)"
		printf '%s\n' "$out" | sed 's/^/  /' | head -n 12
		fail=1
	else
		ran=$((ran + 1))
	fi
done
echo "sim_corpus: timing: $exact exact functions measured equal to mote timing, $differ differ;" \
	"$inrange data-dependent ones within their best..worst, $outside outside"
[ "$differ" -eq 0 ] && [ "$outside" -eq 0 ] || fail=1
echo "sim_corpus: $ran built and ran ($nasync with async fn main, on the micro executor)," \
	"$refused refused by the IR, $library without fn main, $other for another part," \
	"$host host programs (test/host_corpus.sh)"
exit $fail
