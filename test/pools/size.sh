#!/bin/sh
# What Pool(T, N, gen) costs (docs/bytes.md §5.2): plain.mt and gen.mt,
# the same tree in a Pool(Node, 8) and a Pool(Node, 8, gen), built for the
# ATtiny85 by mote size. The generational pool must take exactly one byte
# per slot and one more byte per link in its slots (Node has two links)
# more RAM: 8 + 8 * 2 = 24; every other static must be the same size, and
# plain.mt must have no stale trap site (gen absent costs nothing). Prints
# the RAM and flash of both.
#
# usage: test/pools/size.sh MOTE ROOT

set -u
mote=$1
dir=$2/test/pools
N=8
LINKS=2

field() {  # field FILE WHAT: the number before "of" on the first line
	"$mote" size --sim --target attiny85 "$dir/$1" | sed -n "1s/.*$2 \([0-9]*\) of.*/\1/p"
}
static() {  # static FILE NAME: the size of one static
	"$mote" size --sim --target attiny85 "$dir/$1" | awk -v n="@$2" '$3 == n { print $1 }'
}

pf=$(field plain.mt flash) gf=$(field gen.mt flash)
pr=$(field plain.mt ram) gr=$(field gen.mt ram)
pp=$(static plain.mt pool) gp=$(static gen.mt pool)
if [ -z "$pf" ] || [ -z "$gf" ] || [ -z "$pr" ] || [ -z "$gr" ] || [ -z "$pp" ] || [ -z "$gp" ]; then
	echo "size.sh: mote size failed" >&2
	exit 1
fi
want=$((N + N * LINKS))
echo "Pool(Node, $N): ram $pr, pool $pp, flash $pf; Pool(Node, $N, gen): ram $gr, pool $gp, flash $gf"
echo "gen costs $((gp - pp)) bytes of pool ($want expected), $((gr - pr)) of ram, $((gf - pf)) of flash"
ok=0
[ $((gp - pp)) -eq "$want" ] && [ $((gr - pr)) -eq "$want" ] || ok=1
for s in keys KEYS leftmost len; do
	a=$(static plain.mt $s) b=$(static gen.mt $s)
	[ "$a" = "$b" ] || { echo "size.sh: @$s is $a bytes plain, $b with gen" >&2; ok=1; }
done
if "$mote" size --traps "$dir/plain.mt" | grep -q stale; then
	echo "size.sh: plain.mt has a stale trap site" >&2
	ok=1
fi
exit $ok
