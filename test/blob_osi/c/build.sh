#!/bin/sh
# Builds the C test harness of test/blob_osi/run.sh (harness.o, start.o)
# with Homebrew LLVM's clang for rv32imc, once and not in the suite: the
# objects are committed beside their sources (AGENTS.md, "Tests").
set -eu
cd "$(dirname "$0")"
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
[ -x "$LLVM/clang" ] || { echo "build.sh: no $LLVM/clang (set LLVM)" >&2; exit 2; }
flags="--target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -mno-relax -Os -ffreestanding -fno-builtin -fno-common -Wall -Wextra -Werror"
"$LLVM/clang" $flags -c -o harness.o harness.c
"$LLVM/clang" --target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -mno-relax -c -o start.o start.s
