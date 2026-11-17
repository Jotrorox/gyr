#!/bin/sh
# Builds the linker's fixtures (docs/link.md §9) from src/: the objects and
# archives the suite links, and beside them what a reference linker makes
# of the same objects at the same addresses, which test_link compares
# mote's bytes with. Needs arm-none-eabi-gcc with its binutils, and LLVM
# with the riscv32 target (clang, llvm-ar, llvm-objcopy, ld.lld:
# Homebrew's, or LLVM=/path/to/bin, LLD=/path/to/ld.lld). The suite does
# not run this: it reads the committed files.
#
#   test/link/fixtures/build.sh [rv32ec]
#
# (with rv32ec named, only that variant is built, which needs LLVM only).
# Per variant (thumb-m0plus, thumb-m33, rv32imac, rv32imc):
#
#   libcrc.a        crc32.o, crc32_update_table.o (a long member name), unused.o
#   libfold.a       fold.o: C that calls back into Mote
#   libneeds.a      need_a.o, need_b.o: symbols nothing defines
#   rel_a.o rel_b.o every relocation type the linker applies
#   dup_a.o dup_b.o one COMDAT group in both
#   crc.flash.bin crc.data.bin   libcrc.a linked for crc32 and crc32_calls by the
#   rel.flash.bin rel.data.bin   reference linker with ref.ld; rel_a.o and rel_b.o
#   dup.flash.bin                with mote_cb at MOTE_CB; dup_a.o and dup_b.o
#
# and in thumb-m0plus also libcrc.bsd.a (BSD names and symbol table) and
# libcrc.nosym.a (no symbol table); in rv32imac caller.hex, the
# hand-written caller of test/link/run.sh, linked at the test machine's
# boot address. And rv32ec (-march=rv32ec -mabi=ilp32e, for the rv32e test
# part, docs/rv32.md §14): libcrc.a and libfold.a only, nothing to compare
# with a reference linker (test/link/rv32e runs them).
#
# The addresses (ref.ld, test/unit/test_link.c and test/link/run.sh name
# the same): flash 0x10002000, data 0x20001000, bss 0x20002000, mote_cb
# 0x10000400.

set -eu
cd "$(dirname "$0")"
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
[ -x "$LLVM/clang" ] || { echo "build.sh: no $LLVM/clang (set LLVM)" >&2; exit 2; }
LLD=${LLD:-$LLVM/ld.lld}
[ -x "$LLD" ] || LLD=/opt/homebrew/opt/lld/bin/ld.lld
[ -x "$LLD" ] || LLD=$(command -v ld.lld) || { echo "build.sh: no ld.lld (set LLD)" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linkfix.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
case "$*" in
"" | rv32ec) ;;
*) echo "usage: test/link/fixtures/build.sh [rv32ec]" >&2; exit 2 ;;
esac
[ "$*" = rv32ec ] || command -v arm-none-eabi-gcc >/dev/null ||
	{ echo "build.sh: no arm-none-eabi-gcc" >&2; exit 2; }

# the ilp32e archives: crc32 and the callback fixture, no reference link
build_e() {
	v=$1
	shift
	mkdir -p "$v" "$tmp/$v"
	t=$tmp/$v
	rm -f "$v"/*.a
	for c in crc32 unused fold; do
		"$@" -Os -ffreestanding -c -o "$t/$c.o" "src/$c.c"
	done
	"$@" -Os -ffreestanding -c -o "$t/crc32_update_table.o" src/crc32_update.c
	(cd "$t" && "$LLVM/llvm-ar" rcs libcrc.a crc32.o crc32_update_table.o unused.o &&
		"$LLVM/llvm-ar" rcs libfold.a fold.o)
	cp "$t/libcrc.a" "$t/libfold.a" "$v/"
}
if [ "$*" = rv32ec ]; then
	build_e rv32ec "$LLVM/clang" --target=riscv32-unknown-elf -march=rv32ec -mabi=ilp32e
	exit 0
fi

# variant: compile, assemble, archive, reference-link, objcopy
build() {
	v=$1 isa=$2
	shift 2
	mkdir -p "$v" "$tmp/$v"
	t=$tmp/$v
	rm -f "$v"/*.a "$v"/*.o "$v"/*.bin
	for c in crc32 unused fold; do
		"$@" -Os -ffreestanding -c -o "$t/$c.o" "src/$c.c"
	done
	"$@" -Os -ffreestanding -c -o "$t/crc32_update_table.o" src/crc32_update.c
	"$@" -Os -ffreestanding -c -o "$t/need_a.o" src/needs.c
	"$@" -Os -ffreestanding -DPART_B -c -o "$t/need_b.o" src/needs.c
	for s in rel_a rel_b dup_a dup_b mote_stub; do
		"$@" $ASDEFS -c -o "$t/$s.o" "src/$s.$isa.S"
	done
	(cd "$t" && $AR rcs libcrc.a crc32.o crc32_update_table.o unused.o &&
		$AR rcs libfold.a fold.o && $AR rcs libneeds.a need_a.o need_b.o)
	cp "$t/libcrc.a" "$t/libfold.a" "$t/libneeds.a" "$t/rel_a.o" "$t/rel_b.o" "$t/dup_a.o" \
		"$t/dup_b.o" "$v/"
	$LD -T ref.ld -e crc32 -u crc32 -u crc32_calls -o "$t/crc.elf" "$t/libcrc.a"
	$LD -T ref.ld -e rel_entry -o "$t/rel.elf" "$t/rel_a.o" "$t/rel_b.o" "$t/mote_stub.o"
	$LD -T ref.ld -e dup_a -o "$t/dup.elf" "$t/dup_a.o" "$t/dup_b.o"
	for n in crc rel dup; do
		$OBJCOPY -O binary -j .flash "$t/$n.elf" "$v/$n.flash.bin"
		[ "$n" = dup ] || $OBJCOPY -O binary -j .data "$t/$n.elf" "$v/$n.data.bin"
	done
}

AR=arm-none-eabi-ar LD=arm-none-eabi-ld OBJCOPY=arm-none-eabi-objcopy
ASDEFS=
build thumb-m0plus thumb arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb
ASDEFS=-DV8M
build thumb-m33 thumb arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=soft

# the same archive in BSD's format, and without a symbol table
(cd "$tmp/thumb-m0plus" &&
	"$LLVM/llvm-ar" --format=bsd rcs libcrc.bsd.a crc32.o crc32_update_table.o unused.o &&
	arm-none-eabi-ar rcS libcrc.nosym.a crc32.o crc32_update_table.o unused.o)
cp "$tmp/thumb-m0plus/libcrc.bsd.a" "$tmp/thumb-m0plus/libcrc.nosym.a" thumb-m0plus/

AR="$LLVM/llvm-ar" LD="$LLD --no-relax" OBJCOPY="$LLVM/llvm-objcopy"
ASDEFS=
build rv32imac rv32 "$LLVM/clang" --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32
build rv32imc rv32 "$LLVM/clang" --target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32

# the caller of test/link/run.sh: at the test machine's boot address
"$LLVM/clang" --target=riscv32-unknown-elf -march=rv32imac -mno-relax -c -o "$tmp/caller.o" \
	src/caller.rv32.S
"$LLD" -Ttext=0x10000000 -e 0x10000000 -o "$tmp/caller.elf" "$tmp/caller.o"
"$LLVM/llvm-objcopy" -O ihex "$tmp/caller.elf" rv32imac/caller.hex

build_e rv32ec "$LLVM/clang" --target=riscv32-unknown-elf -march=rv32ec -mabi=ilp32e

ls -l thumb-m0plus thumb-m33 rv32imac rv32imc rv32ec
