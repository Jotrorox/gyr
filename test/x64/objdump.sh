#!/bin/sh
# The x86-64 encoder's forms against LLVM (Phase 4 task 69, docs/x64.md §7):
# test_x64_enc --source writes every case of test/unit/test_x64_enc.c as
# Intel-syntax assembly, LLVM's assembler (llvm-mc, or clang's integrated
# one) assembles it, llvm-objdump -d -M intel disassembles the object (on a
# Mac /usr/bin/objdump is Apple's llvm-objdump), and the output is compared
# with the committed fixture test/x64/forms.objdump (UPDATE=1 rewrites it).
# Then the suite's test (test_x64_enc, which needs no LLVM) runs against it.
# Not in the suite: skipped (exit 0, one line) without an assembler and an
# llvm-objdump.
#
# usage: test/x64/objdump.sh BUILD_DIR [ROOT]   (BUILD_DIR holds test_x64_enc)

set -u
build=$1
root=${2:-$(cd "$(dirname "$0")/../.." && pwd)}
fixture=$root/test/x64/forms.objdump
tmp=$(mktemp -d "${TMPDIR:-/tmp}/x64_objdump.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
objdump=
for o in llvm-objdump /usr/bin/objdump; do
	if command -v "$o" >/dev/null 2>&1 && "$o" --version 2>/dev/null | grep -q 'LLVM'; then
		objdump=$o
		break
	fi
done
"$build/test_x64_enc" --source >"$tmp/forms.s" || exit 1
if command -v llvm-mc >/dev/null 2>&1; then
	llvm-mc -triple=x86_64-linux-gnu -filetype=obj "$tmp/forms.s" -o "$tmp/forms.o" || exit 1
elif command -v clang >/dev/null 2>&1; then
	clang --target=x86_64-linux-gnu -c -x assembler "$tmp/forms.s" -o "$tmp/forms.o" || exit 1
else
	objdump=
fi
if [ -z "$objdump" ]; then
	echo "x64 objdump: skipped (no LLVM assembler and llvm-objdump)"
	exit 0
fi
# the object's name is the one line that would differ from machine to machine
(cd "$tmp" && "$objdump" -d -M intel forms.o) >"$tmp/forms.objdump" || exit 1
ver=$("$objdump" --version | sed -n 's/^ *\(.*LLVM version [0-9.]*\).*/\1/p' | head -n 1)
if [ "${UPDATE:-0}" = 1 ]; then
	cp "$tmp/forms.objdump" "$fixture"
	echo "x64 objdump: $fixture written ($ver)"
elif ! cmp -s "$tmp/forms.objdump" "$fixture"; then
	echo "FAIL x64 objdump: $ver's output differs from test/x64/forms.objdump (UPDATE=1 rewrites it)"
	diff "$fixture" "$tmp/forms.objdump" | head -n 20 | sed 's/^/      /'
	exit 1
fi
"$build/test_x64_enc" "$root/src/x64_enc.h" "$root/test/unit/test_x64_enc.c" "$fixture"
