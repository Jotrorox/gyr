#!/bin/sh
# The size comparison of docs/avr.md §13 and the Phase 1 size gate: five
# small programs in Mote (bench/*.mt) and in C (bench/c/*.c), flash bytes
# of each, against the committed table bench/sizes.txt.
#
#   bench/size.sh            measure and compare with the table
#   UPDATE=1 bench/size.sh   rewrite the table with the measured sizes
#
# The Mote column is `mote size --target attiny85` (the image: vectors,
# startup, code and flash data). The C column is avr-gcc -Os
# -mmcu=attiny85 -DF_CPU=1000000UL, .text plus .data; it is measured only
# when avr-gcc is there (AVR_GCC, else avr-gcc on the PATH, else
# /opt/homebrew/opt/avr-gcc@14/bin/avr-gcc; AVR_OBJCOPY, else avr-objcopy)
# and otherwise kept from the table.
#
# Fails (exit 1) when blink is over 120 bytes (the Phase 1 gate, doc.pdf:
# "Mote compiles a blinking LED to under 120 bytes"), when a program is
# more than 10 % larger than its avr-gcc -Os equivalent (task 16), or when
# a Mote row is larger than the table says without the table being
# updated. A row that shrank is reported and passes; UPDATE=1 records it.
# Without avr-gcc the C column comes from the table, so the script runs
# (and CI runs it) anywhere.
#
# env: MOTE  the mote binary (default: built into build-bench/ by build.sh)

set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2
table=bench/sizes.txt
update=${UPDATE:-0}

if [ -z "${MOTE:-}" ]; then
	OUT="$root/build-bench" "$root/build.sh" || { echo "size.sh: build failed" >&2; exit 2; }
	MOTE=$root/build-bench/mote
fi

gcc=${AVR_GCC:-}
if [ -z "$gcc" ]; then
	gcc=$(command -v avr-gcc 2>/dev/null || true)
	[ -n "$gcc" ] || gcc=/opt/homebrew/opt/avr-gcc@14/bin/avr-gcc
fi
[ -x "$gcc" ] || gcc=
objcopy=${AVR_OBJCOPY:-$(command -v avr-objcopy 2>/dev/null || true)}
if [ -n "$gcc" ] && [ -z "$objcopy" ] && [ -x "$(dirname "$gcc")/avr-objcopy" ]; then
	objcopy=$(dirname "$gcc")/avr-objcopy
fi
[ -n "$objcopy" ] || gcc=
tmp=$(mktemp -d "${TMPDIR:-/tmp}/bench.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

# old NAME COLUMN: the committed value (2 = Mote, 3 = C), or empty.
old() {
	[ -f "$table" ] && awk -v n="$1" -v c="$2" '$1 == n { print $c }' "$table"
}

fail=0
: >"$tmp/rows"
for prog in blink counter uart checksum debounce; do
	mote=$("$MOTE" size --target attiny85 "bench/$prog.mt" 2>"$tmp/err" |
		awk 'NR == 1 && $1 == "flash" { print $2 }')
	if [ -z "$mote" ]; then
		echo "size.sh: mote could not build bench/$prog.mt:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	c=
	if [ -n "$gcc" ]; then
		"$gcc" -Os -mmcu=attiny85 -DF_CPU=1000000UL -o "$tmp/$prog.elf" "bench/c/$prog.c" &&
			"$objcopy" -O binary -j .text -j .data "$tmp/$prog.elf" "$tmp/$prog.bin" &&
			c=$(wc -c <"$tmp/$prog.bin" | tr -d ' ')
	fi
	[ -n "$c" ] || c=$(old "$prog" 3)
	[ -n "$c" ] || c=-
	was=$(old "$prog" 2)
	if [ "$c" = - ]; then ratio=-; else ratio=$(awk -v m="$mote" -v c="$c" 'BEGIN { printf "%.2f", m / c }'); fi
	printf '%-10s %6s %8s %6s\n' "$prog" "$mote" "$c" "$ratio" >>"$tmp/rows"
	if [ -n "$was" ] && [ "$mote" -gt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/$prog.mt grew from $was to $mote bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$was" ] && [ "$mote" -lt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/$prog.mt shrank from $was to $mote bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/$prog.mt has no row in $table; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	if [ "$prog" = blink ] && [ "$mote" -gt 120 ]; then
		echo "size.sh: blink is $mote bytes, over the 120-byte gate"
		fail=1
	fi
	if [ "$c" != - ] && [ $((mote * 100)) -gt $((c * 110)) ]; then
		echo "size.sh: bench/$prog.mt is $mote bytes, more than 10 % over avr-gcc's $c"
		fail=1
	fi
done

if [ "$update" = 1 ]; then
	{
		echo "# Flash bytes of the five bench programs (bench/size.sh): Mote's image"
		echo "# (mote size --target attiny85) and avr-gcc -Os -mmcu=attiny85 (.text +"
		echo "# .data), and Mote / C. Regenerate with UPDATE=1 bench/size.sh in the"
		echo "# commit that changes a size; CI fails when a Mote row grows otherwise,"
		echo "# when blink passes 120 bytes, or when a ratio passes 1.10. Where Mote"
		echo "# is larger, the reason is in the notes below the table."
		printf '%-10s %6s %8s %6s\n' program mote avr-gcc ratio
		cat "$tmp/rows"
		[ -f "$table" ] && sed -n '/^# notes/,$p' "$table"
	} >"$tmp/table"
	cp "$tmp/table" "$table"
	echo "size.sh: wrote $table"
fi
cat "$tmp/rows"
exit $fail
