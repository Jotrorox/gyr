#!/bin/sh
# Assembles the RV32 simulator's test programs (*.s) into the Intel HEX
# files the golden cases run (docs/sim_rv32.md §11). Needs LLVM with the
# riscv32 target (clang, llvm-objcopy, llvm-objdump: Homebrew's, or
# LLVM=/path/to/bin) and ld.lld (beside them, Homebrew's lld, or on PATH;
# LLD=/path/to/ld.lld); the suite does not run this, it runs the committed
# .hex files. Code goes to the test machines' flash at 0x10000000, a
# section .ram to their SRAM at 0x20000000. A program's ISA is the -march
# of its "# march: ..." line (default rv32imac_zicsr), its address that of
# its "# text: ..." line. A program with a PROG.thumb.asm beside it is a
# mixed machine's (docs/sim_rv32.md §8): that file is the Cortex-M33's
# code, assembled by the same clang for thumbv8m.main at 0x10000000, and
# PROG.hex holds both.
#
#   test/sim/rv32/assemble.sh [prog.s...]     (default: every .s here)
#
# For disasm.s it also checks that `mote sim --disasm` prints what
# llvm-objdump -d -M no-aliases prints (without its headers, symbols and
# <label> suffixes), when ./mote is built: MOTE=path overrides it.

set -eu
cd "$(dirname "$0")"
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
[ -x "$LLVM/clang" ] || { echo "assemble.sh: no $LLVM/clang (set LLVM)" >&2; exit 2; }
LLD=${LLD:-$LLVM/ld.lld}
[ -x "$LLD" ] || LLD=/opt/homebrew/opt/lld/bin/ld.lld
[ -x "$LLD" ] || LLD=$(command -v ld.lld) || { echo "assemble.sh: no ld.lld (set LLD)" >&2; exit 2; }
MOTE=${MOTE:-../../../mote}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/rvasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
# A test machine's mask ROM (docs/sim_esp.md §14): PROG.romasm to the ELF
# file PROG.elf, its code at 0 and its data's initial values at 0x20007000,
# symbols kept (maskrom.machine records its SHA-256)
for r in *.romasm; do
	[ $# -eq 0 ] || [ "$1" = "$r" ] || continue
	b=${r%.romasm}
	"$LLVM/clang" --target=riscv32-unknown-elf -march=rv32imac_zicsr -mno-relax -x assembler \
		-c -o "$tmp/$b.o" "$r"
	"$LLD" --image-base=0 -Ttext=0 -Tdata=0x20007000 -e 0 -o "$b.elf" "$tmp/$b.o"
	echo "$b.elf: sha256 $(shasum -a 256 "$b.elf" | cut -d ' ' -f 1)"
done
[ $# -gt 0 ] || set -- *.s
for s in "$@"; do
	case $s in *.romasm) continue ;; esac
	b=${s%.s}
	march=$(sed -n 's/^# march: *//p' "$s" | head -n 1)
	"$LLVM/clang" --target=riscv32-unknown-elf "-march=${march:-rv32imac_zicsr}" -mno-relax \
		-c -o "$tmp/$b.o" "$s"
	text=$(sed -n 's/^# text: *//p' "$s" | head -n 1)
	"$LLD" "-Ttext=${text:-0x10000000}" --section-start=.ram=0x20000000 -e "${text:-0x10000000}" \
		-o "$tmp/$b.elf" "$tmp/$b.o"
	"$LLVM/llvm-objcopy" -O ihex "$tmp/$b.elf" "$b.hex"
	# smoke.bin is smoke.hex as a raw binary (bin.sim)
	[ "$b" != smoke ] || "$LLVM/llvm-objcopy" -O binary "$tmp/$b.elf" "$b.bin"
	if [ -f "$b.thumb.asm" ]; then
		"$LLVM/clang" --target=thumbv8m.main-none-eabi -mcpu=cortex-m33 -x assembler \
			-c -o "$tmp/$b.t.o" "$b.thumb.asm"
		"$LLD" -Ttext=0x10000000 -e 0x10000000 -o "$tmp/$b.t.elf" "$tmp/$b.t.o"
		"$LLVM/llvm-objcopy" -O ihex "$tmp/$b.t.elf" "$tmp/$b.t.hex"
		# the Cortex-M33's records, then the Hazard3's with the end record
		{ grep -v '^:00000001FF' "$tmp/$b.t.hex"; cat "$b.hex"; } > "$tmp/$b.both.hex"
		cp "$tmp/$b.both.hex" "$b.hex"
	fi
	if [ "$b" = disasm ] && [ -x "$MOTE" ]; then
		"$LLVM/llvm-objdump" -d -M no-aliases "$tmp/$b.elf" |
			sed -n 's/ <[^>]*>$//; /^[ 0-9a-f]*: /p' > "$tmp/llvm.txt"
		"$MOTE" sim --disasm "$b.hex" --machine hazard3.machine > "$tmp/mote.txt"
		diff "$tmp/llvm.txt" "$tmp/mote.txt" ||
			{ echo "assemble.sh: mote sim --disasm differs from llvm-objdump" >&2; exit 1; }
		echo "disasm: identical to llvm-objdump ($(wc -l < "$tmp/mote.txt" | tr -d ' ') lines)"
	fi
done
