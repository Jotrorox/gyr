#!/bin/sh
# return e from f costs what '?' costs (docs/calls.md §5, doc.pdf
# "Errors"): parse.gyr and parse_try.gyr, the same parser written with each,
# built for the ATtiny85 by gyr size. Compare the whole images there and
# the parser itself on Thumb and size-optimized WebAssembly. A difference
# in one function can disappear into the next function's alignment.
#
# usage: test/return_from/size.sh GYR ROOT

set -u
gyr=$1
dir=$2/test/return_from
SLACK=8

flash() {
	"$gyr" size --sim --target attiny85 "$dir/$1" | sed -n 's/^flash \([0-9]*\) of.*/\1/p'
}

parser() {
	file=$1
	shift
	"$gyr" size "$@" "$dir/$file" | awk '$NF == "rec" {print $1}'
}

compare() {
	name=$1
	shift
	measure=$1
	shift
	a=$("$measure" parse.gyr "$@")
	b=$("$measure" parse_try.gyr "$@")
	if [ -z "$a" ] || [ -z "$b" ]; then
		echo "size.sh: gyr size failed for $name" >&2
		exit 1
	fi
	d=$((a - b))
	[ "$d" -lt 0 ] && d=$((-d))
	echo "$name return ... from: $a bytes; '?': $b bytes; difference $d (at most $SLACK)"
	[ "$d" -le "$SLACK" ] || exit 1
}

compare attiny85 flash
compare wasm32 parser --host wasm32 -Os
# The fixed point for known registers must survive a change of C compiler
# or instrumentation. Losing the known tag values adds two movs to rec.
compare rp2040 parser --sim --target rp2040
