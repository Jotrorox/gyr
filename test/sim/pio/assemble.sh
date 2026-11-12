#!/bin/sh
# Assembles the PIO simulator test programs (*.s) into the Intel HEX files
# the golden cases run (docs/sim_pio.md §10), as test/sim/rp2/assemble.sh
# does, with test/sim/rp2 on the include path for rp2.inc and rp2end.inc.
# Needs the GNU Arm toolchain; the suite runs the committed .hex files.
#
#   test/sim/pio/assemble.sh [prog.s...]     (default: every .s here)

set -eu
cd "$(dirname "$0")"
command -v arm-none-eabi-as >/dev/null || { echo "assemble.sh: no arm-none-eabi-as" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/pioasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- *.s
for s in "$@"; do
	b=${s%.s}
	arm-none-eabi-as -mcpu=cortex-m0plus -mthumb -I ../rp2 -o "$tmp/$b.o" "$s"
	arm-none-eabi-ld -Ttext=0x10000100 --section-start=.ram=0x20000000 -e 0x10000100 \
		-o "$tmp/$b.elf" "$tmp/$b.o"
	arm-none-eabi-objcopy -O ihex "$tmp/$b.elf" "$b.hex"
done
