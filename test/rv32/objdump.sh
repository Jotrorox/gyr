#!/bin/sh
# The RV32 backend's listing against llvm-objdump (docs/rv32.md §9): the
# programs below are built for each test part, and every instruction of
# `gyr build --asm` must read as `llvm-objdump -d -M no-aliases` prints it
# from the ELF file beside the image: the same address, mnemonic and
# operands. Skipped (exit 0, one line) without llvm-objdump in PATH or
# Homebrew's LLVM.
#
# usage: test/rv32/objdump.sh GYR ROOT

set -u
gyr=$1
root=$2
objdump=$(command -v llvm-objdump 2>/dev/null || true)
[ -n "$objdump" ] || [ ! -x /opt/homebrew/opt/llvm/bin/llvm-objdump ] ||
	objdump=/opt/homebrew/opt/llvm/bin/llvm-objdump
if [ -z "$objdump" ]; then
	echo "rv32 objdump: skipped (no llvm-objdump)"
	exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/rv32_objdump.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
n=0
for part in rv32full rv32noa rv32e; do
	for prog in test/rv32/sel/arith.gyr test/rv32/sel/mem.gyr test/rv32/sel/wide.gyr test/rv32/sel/abi.gyr \
		test/rv32/isr.gyr test/rv32/zb.gyr test/rv32/atomics.gyr test/rv32/compress.gyr \
		test/rv32/size/returns.gyr test/rv32/size/registers.gyr test/return_from/frames.gyr; do
		[ -f "$root/$prog" ] || continue
		dir=$(dirname "$root/$prog")
		base=$(basename "$prog" .gyr)
		if ! (cd "$dir" && "$gyr" build --sim --target "$part" -o "$tmp/$base.hex" "$base.gyr") >/dev/null 2>&1; then
			continue   # not for this part (the E part's 2 KB)
		fi
		(cd "$dir" && "$gyr" build --sim --target "$part" --asm "$base.gyr") 2>/dev/null |
			awk '/^[0-9a-f]+: / { $2 = ""; $0 = $0; $1 = $1; print }' >"$tmp/gyr.txt"
		"$objdump" -d -M no-aliases --mattr=+m,+a,+c,+zba,+zbb,+zbs,+zbkb --no-show-raw-insn "$tmp/$base.elf" |
			awk '/^ *[0-9a-f]+:/ { sub(/<[^>]*>/, ""); $1 = $1; print }' >"$tmp/llvm.txt"
		# by address: llvm also prints the padding between parts (zeros,
		# c.unimp) and the bytes after them, and .ramtext in its own order
		nl=$(wc -l <"$tmp/gyr.txt")
		awk 'NR == FNR { sub(/ *$/, ""); m[$1] = $0; next }
			{ sub(/ *$/, "") } ($1 in m) { print }' "$tmp/gyr.txt" "$tmp/llvm.txt" | sort >"$tmp/llvm2.txt"
		sed 's/ *$//' "$tmp/gyr.txt" | sort >"$tmp/gyr2.txt"
		n=$((n + nl))
		if ! cmp -s "$tmp/gyr2.txt" "$tmp/llvm2.txt"; then
			echo "FAIL $prog on the $part: the listing differs from llvm-objdump's"
			diff "$tmp/llvm2.txt" "$tmp/gyr2.txt" | head -n 6 | sed 's/^/      /'
			fail=$((fail + 1))
		fi
	done
done
echo "rv32 objdump: $n instructions as llvm-objdump prints them, $fail programs differ"
[ "$fail" -eq 0 ]
