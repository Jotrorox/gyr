#!/bin/sh
# The AArch64 encoder's forms against LLVM (Phase 4 task 79, docs/host.md):
# test_a64_forms --source writes every row of test/unit/test_a64_forms.c
# as assembly, llvm-mc assembles it, llvm-objdump --no-print-imm-hex
# disassembles the object, and the output is compared with the committed
# fixture test/a64/forms.objdump (UPDATE=1 rewrites it). Then the suite's
# test (test_a64_forms, which needs no LLVM) runs against the fixture.
# Not in the suite: skipped (exit 0, one line) without llvm-mc and
# llvm-objdump in PATH, in $LLVM/bin or in Homebrew's LLVM.
#
# usage: test/a64/objdump.sh BUILD_DIR [ROOT]   (BUILD_DIR holds test_a64_forms)

set -u
build=$1
root=${2:-$(cd "$(dirname "$0")/../.." && pwd)}
bin=
for d in "${LLVM:-}/bin" /opt/homebrew/opt/llvm@22/bin /opt/homebrew/opt/llvm/bin \
	/usr/local/opt/llvm/bin; do
	if [ -x "$d/llvm-mc" ] && [ -x "$d/llvm-objdump" ]; then
		bin=$d
		break
	fi
done
if [ -z "$bin" ] && command -v llvm-mc >/dev/null 2>&1 && command -v llvm-objdump >/dev/null 2>&1; then
	bin=$(dirname "$(command -v llvm-mc)")
fi
if [ -z "$bin" ]; then
	echo "a64 objdump: skipped (no llvm-mc and llvm-objdump)"
	exit 0
fi
fixture=$root/test/a64/forms.objdump
tmp=$(mktemp -d "${TMPDIR:-/tmp}/a64_objdump.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

"$build/test_a64_forms" --source >"$tmp/forms.s" || exit 1
"$bin/llvm-mc" -triple=aarch64-linux-gnu -mattr=+dotprod,+crc,+aes -filetype=obj "$tmp/forms.s" -o "$tmp/forms.o" || exit 1
# the object's name is the one line that would differ from machine to machine
(cd "$tmp" && "$bin/llvm-objdump" -d --no-print-imm-hex forms.o) >"$tmp/forms.objdump" || exit 1
ver=$("$bin/llvm-objdump" --version | sed -n 's/^ *\(.*LLVM version [0-9.]*\).*/\1/p' | head -n 1)
if [ "${UPDATE:-0}" = 1 ]; then
	cp "$tmp/forms.objdump" "$fixture"
	echo "a64 objdump: $fixture written ($ver)"
elif ! cmp -s "$tmp/forms.objdump" "$fixture"; then
	echo "FAIL a64 objdump: $ver's output differs from test/a64/forms.objdump (UPDATE=1 rewrites it)"
	diff "$fixture" "$tmp/forms.objdump" | head -n 20 | sed 's/^/      /'
	exit 1
fi
"$build/test_a64_forms" "$root/src/a64_enc.h" "$fixture"
