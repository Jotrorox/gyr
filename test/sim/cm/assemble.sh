#!/bin/sh
# Assembles the Cortex-M simulator's test programs (*.s) into the Intel
# HEX files the golden cases run (docs/sim_cm.md §11). Needs the GNU Arm
# toolchain (arm-none-eabi-as, -ld, -objcopy); the suite does not run
# this, it runs the committed .hex files. Code goes to the test machine's
# flash at 0x10000000, a section .ram to its SRAM at 0x20000000.
#
#   test/sim/cm/assemble.sh [prog.s...]     (default: every .s here)

set -eu
cd "$(dirname "$0")"
command -v arm-none-eabi-as >/dev/null || { echo "assemble.sh: no arm-none-eabi-as" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cmasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- *.s
for s in "$@"; do
	b=${s%.s}
	# a program marked "@ arch: armv8-m.main" is the Cortex-M33's, with its FPU
	if grep -q "^@ arch: armv8-m.main" "$s"; then
		arm-none-eabi-as -march=armv8-m.main+fp -mfpu=fpv5-sp-d16 -mthumb -o "$tmp/$b.o" "$s"
	else
		arm-none-eabi-as -mcpu=cortex-m0plus -mthumb -o "$tmp/$b.o" "$s"
	fi
	arm-none-eabi-ld -Ttext=0x10000000 --section-start=.ram=0x20000000 -e 0x10000000 \
		-o "$tmp/$b.elf" "$tmp/$b.o"
	arm-none-eabi-objcopy -O ihex "$tmp/$b.elf" "$b.hex"
done
