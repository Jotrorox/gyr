#!/bin/sh
# Assembles the ESP simulator test programs (*.s) into the Intel HEX files
# the golden cases run (docs/sim_esp.md §10). Needs LLVM with the riscv32
# target (clang, llvm-objcopy: Homebrew's, or LLVM=/path/to/bin) and ld.lld
# (beside them, Homebrew's lld, or on PATH; LLD=/path/to/ld.lld); the suite
# does not run this, it runs the committed .hex files. Code goes where the
# part's core enters the image, 0x42000020 in the cache's instruction
# window (RISCV.boot of both manifests); a section .ram goes to the SRAM,
# 0x3FC80000 on the ESP32-C3 and at the address of a program's "# ram: ..."
# line on another part. A program's ISA is the -march of its "# march:
# ..." line (default rv32imc_zicsr, the ESP32-C3's).
#
#   test/sim/esp/assemble.sh [prog.s...]     (default: every .s here)

set -eu
cd "$(dirname "$0")"
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
[ -x "$LLVM/clang" ] || { echo "assemble.sh: no $LLVM/clang (set LLVM)" >&2; exit 2; }
LLD=${LLD:-$LLVM/ld.lld}
[ -x "$LLD" ] || LLD=/opt/homebrew/opt/lld/bin/ld.lld
[ -x "$LLD" ] || LLD=$(command -v ld.lld) || { echo "assemble.sh: no ld.lld (set LLD)" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/espasm.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
[ $# -gt 0 ] || set -- *.s
for s in "$@"; do
	b=${s%.s}
	march=$(sed -n 's/^# march: *//p' "$s" | head -n 1)
	ram=$(sed -n 's/^# ram: *//p' "$s" | head -n 1)
	"$LLVM/clang" --target=riscv32-unknown-elf "-march=${march:-rv32imc_zicsr}" -mno-relax \
		-c -o "$tmp/$b.o" "$s"
	"$LLD" -Ttext=0x42000020 "--section-start=.ram=${ram:-0x3FC80000}" -e 0x42000020 \
		-o "$tmp/$b.elf" "$tmp/$b.o"
	"$LLVM/llvm-objcopy" -O ihex "$tmp/$b.elf" "$b.hex"
done
