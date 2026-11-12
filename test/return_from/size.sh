#!/bin/sh
# return e from f costs what '?' costs (docs/calls.md §5, doc.pdf
# "Errors"): parse.mt and parse_try.mt, the same parser written with each,
# built for the ATtiny85 by mote size; their images must be the same size
# within SLACK bytes. Prints both numbers.
#
# usage: test/return_from/size.sh MOTE ROOT

set -u
mote=$1
dir=$2/test/return_from
SLACK=8

flash() {
	"$mote" size --sim --target attiny85 "$dir/$1" | sed -n 's/^flash \([0-9]*\) of.*/\1/p'
}

a=$(flash parse.mt)
b=$(flash parse_try.mt)
if [ -z "$a" ] || [ -z "$b" ]; then
	echo "size.sh: mote size failed" >&2
	exit 1
fi
d=$((a - b))
[ "$d" -lt 0 ] && d=$((-d))
echo "return ... from: $a bytes; '?': $b bytes; difference $d (at most $SLACK)"
[ "$d" -le "$SLACK" ]
