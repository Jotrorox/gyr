#!/bin/sh
# Every program of test/enums (docs/enums.md §10) on the three parts with
# data stacks, with the write hook's side table of each build: `gyr sim
# PROG.gyr --until 100ms` for the ATmega328P (gyr.toml's part) and with
# --target rp2040 and rp2350. A program checks itself with assert, so it passes when
# main returns (`stop break`) and nothing reset the part: a failed assert
# traps, and the trap resets it. An async fn main does not return: it
# passes when the executor idles with no reset: asleep in the AVR's idle
# mode, or in WFI on the RP2040 and RP2350 (docs/exec.md §13). Fails on a build or simulator
# error, a write-hook hit (both make gyr sim exit 1), a reset, or a
# program that does not end. A case is a .gyr file with fn main, without
# error annotations, whose directive names no other part.
#
# usage: test/enums/run.sh GYR ROOT

set -u
gyr=$1
root=$(cd "$2" && pwd) || exit 2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
fail=0
ran=0
cd "$root/test/enums" || exit 2
for f in $(find . -name '*.gyr' -type f | sort); do
	grep -q 'error@' "$f" && continue
	exp=${f%.gyr}.expected
	if [ -f "$exp" ] && [ "$(tail -n 1 "$exp")" != '--- exit 0' ]; then
		continue   # a golden that expects an error
	fi
	grep -q '^fn main\|^async fn main' "$f" || continue
	first=$(head -n 1 "$f")
	case $first in *--target*) continue ;; esac
	dir=${f%/*}
	base=${f##*/}
	parts="atmega328p rp2040 rp2350"
	end='^stop      break'
	if grep -q '^async fn main' "$f"; then
		end='^stop      \(break\|until (asleep, \(idle\|wfi\))\)'
	fi
	for part in $parts; do
		out=$(cd "$dir" && "$gyr" sim "$base" --target "$part" --until 100ms 2>&1)
		rc=$?
		ran=$((ran + 1))
		if [ "$rc" -ne 0 ] || ! printf '%s\n' "$out" | grep -q "$end" ||
			printf '%s\n' "$out" | grep -q '^reset'; then
			echo "FAIL $f on the $part (exit $rc)"
			printf '%s\n' "$out" | head -n 6 | sed 's/^/      /'
			fail=$((fail + 1))
		fi
	done
done
echo "enums: $ran runs, $fail failed"
[ "$fail" -eq 0 ]
