#!/bin/sh
# Assembles test/hw/esp32c3/blink/blink.S into blink.text.bin, the one
# segment of the blink image (docs/esp.md §11). Needs LLVM with the
# riscv32 target (clang, ld.lld, llvm-objcopy, llvm-objdump; Homebrew's are
# looked for);
# not in the suite: the binary is committed.
#
# usage: test/hw/esp32c3/assemble.sh     env: LLVM (its bin directory)

set -eu
here=$(cd "$(dirname "$0")" && pwd)
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
# tool NAME: in $LLVM, else on PATH (Homebrew keeps lld in a package of its own)
tool() {
	if [ -x "$LLVM/$1" ]; then echo "$LLVM/$1"; else command -v "$1"; fi
}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-esp-as.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$(tool clang)" --target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -c \
	-o "$tmp/blink.o" "$here/blink/blink.S"
"$(tool ld.lld)" -Ttext=0x40380000 -e _start -o "$tmp/blink.elf" "$tmp/blink.o"
"$(tool llvm-objcopy)" -O binary -j .text "$tmp/blink.elf" "$here/blink/blink.text.bin"
"$(tool llvm-objdump)" -d -M no-aliases "$tmp/blink.elf" | sed -n '/<_start>/,$p' >"$here/blink/blink.lst"
wc -c "$here/blink/blink.text.bin"
