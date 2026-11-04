#!/bin/sh
# Assembles the simulator test programs (*.s) into the Intel HEX files the
# golden cases run. Needs avr-binutils (avr-as, avr-ld, avr-objcopy); the
# suite does not run this, it runs the committed .hex files.
#
#   test/sim/assemble.sh [prog.s...]     (default: every .s here)

set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/simasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- *.s
for s in "$@"; do
	b=${s%.s}
	avr-as -mmcu=attiny85 -o "$tmp/$b.o" "$s"
	avr-ld -m avr25 -Ttext=0 -o "$tmp/$b.elf" "$tmp/$b.o"
	avr-objcopy -O ihex "$tmp/$b.elf" "$b.hex"
done
