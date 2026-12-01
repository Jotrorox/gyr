#!/bin/sh
# Assembles the nRF52840 simulator test programs (*.s) into the Intel HEX
# files the golden cases run (docs/targets.md, "Nordic nRF52"). Needs the
# GNU Arm toolchain (arm-none-eabi-as, -ld, -objcopy); the suite does not
# run this, it runs the committed .hex files. The vector table goes to
# 0x27000, above the MBR and the SoftDevice (CORTEX.vectors); a section
# .ram goes to the SRAM at 0x20000008.
#
#   test/sim/nrf/assemble.sh [prog.s...]     (default: every .s here)

set -eu
cd "$(dirname "$0")"
command -v arm-none-eabi-as >/dev/null || { echo "assemble.sh: no arm-none-eabi-as" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/nrfasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- *.s
for s in "$@"; do
	b=${s%.s}
	arm-none-eabi-as -mcpu=cortex-m4 -mthumb -o "$tmp/$b.o" "$s"
	arm-none-eabi-ld -Ttext=0x27000 --section-start=.ram=0x20000008 -e 0x27000 \
		-o "$tmp/$b.elf" "$tmp/$b.o"
	arm-none-eabi-objcopy -O ihex "$tmp/$b.elf" "$b.hex"
done
