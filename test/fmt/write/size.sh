#!/bin/sh
# What the buffer formatter costs in flash (docs/fmt.md §9.5; doc.pdf:
# "respond_fmt uses the Tier 1 buffer formatter, about 1 KB of flash"):
# size.gyr is base.gyr with one fmt.write that uses every conversion but the
# 64-bit ones (text, u32, i32, bool, q<8,8>, a string), and the formatter
# is the difference of their images, by gyr size, on each part of PARTS.
# The gate: at most LIMIT bytes on the RP2040 and the RP2350. The
# ATmega328P's number is recorded and held to AVR_LIMIT (an 8-bit part
# pays for 32-bit division and the 64-bit product of add_q).
#
# The numbers are committed in size.txt and compared (UPDATE=1 rewrites
# it): a change of the formatter's size is a change of that file.
#
# usage: test/fmt/write/size.sh GYR ROOT

set -u
gyr=$1
dir=$2/test/fmt/write
PARTS="rp2040 rp2350 atmega328p"
LIMIT=1024
AVR_LIMIT=2048
tmp=$(mktemp "${TMPDIR:-/tmp}/gyr-fmtsize.XXXXXX") || exit 2
trap 'rm -f "$tmp"' EXIT

flash() {  # flash FILE PART: the image's bytes of flash
	"$gyr" size --target "$2" "$dir/$1" | sed -n '1s/^flash \([0-9]*\) of.*/\1/p'
}

fail=0
{
	echo "# the buffer formatter's flash cost (test/fmt/write/size.sh): part, base.gyr, size.gyr, the difference"
	for p in $PARTS; do
		b=$(flash base.gyr "$p")
		s=$(flash size.gyr "$p")
		if [ -z "$b" ] || [ -z "$s" ]; then
			echo "size.sh: gyr size failed for $p" >&2
			exit 1
		fi
		echo "$p $b $s $((s - b))"
	done
} >"$tmp" || exit 1
while read -r p b s d; do
	case $p in
	'#'*) continue ;;
	atmega328p) limit=$AVR_LIMIT ;;
	*) limit=$LIMIT ;;
	esac
	echo "the buffer formatter on the $p: $d bytes of flash (at most $limit)"
	if [ "$d" -gt "$limit" ]; then
		echo "size.sh: $d bytes on the $p, more than $limit" >&2
		fail=1
	fi
done <"$tmp"
if [ "${UPDATE:-0}" = 1 ]; then
	cp "$tmp" "$dir/size.txt"
elif ! cmp -s "$tmp" "$dir/size.txt"; then
	echo "size.sh: the sizes differ from size.txt (UPDATE=1 rewrites it)" >&2
	diff -u "$dir/size.txt" "$tmp" | sed 's/^/      /' >&2
	fail=1
fi
exit $fail
