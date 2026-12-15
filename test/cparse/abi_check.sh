#!/bin/sh
# Checks the bundled C parser's layouts and constants against C compilers
# of the targets (docs/cparse.md §9.3): for every golden case of decl/,
# layout/ and const/ that is valid C for a compiler, `gyr cparse
# --asserts` writes each size, alignment, offset, enumerator and constant
# (value and type) as a C11 _Static_assert, and the target's compiler
# checks them against the header itself. Not part of the suite: it needs
# the cross compilers. A missing compiler skips its ABI and says so.
#
#   arm    arm-none-eabi-gcc (ARM_GCC)
#   rv32   clang --target=riscv32 (CLANG, default: Homebrew LLVM's, else clang)
#   avr    clang --target=avr     (no avr-gcc was at hand; AVR_GCC names one:
#          then it is used, and settles what clang's layout only suggests)
#   ilp32  clang --target=mipsel-linux-gnu, whose o32 ABI has the default
#          model's sizes, alignments and signed char
#
# usage: test/cparse/abi_check.sh GYR ROOT

set -u
export LC_ALL=C

[ $# -eq 2 ] || { echo "usage: abi_check.sh GYR ROOT" >&2; exit 2; }
case $1 in /* | [A-Za-z]:/*) gyr=$1 ;; *) gyr=$(pwd)/$1 ;; esac
root=$(cd "$2" && pwd)

ARM_GCC=${ARM_GCC:-arm-none-eabi-gcc}
if [ -z "${CLANG:-}" ]; then
	CLANG=clang
	[ -x /opt/homebrew/opt/llvm/bin/clang ] && CLANG=/opt/homebrew/opt/llvm/bin/clang
fi

# Cases that are not C a compiler accepts, on purpose.
skip_case() {
	case $1 in
	decl/static_assert.h) echo "holds assertions that fail" ;;
	decl/extern_c.h) echo "is C++'s extern \"C\"" ;;
	decl/skipped_only.h) echo "declares an __int128" ;;
	decl/libc.h | decl/verbose.h) echo "needs a C library's headers" ;;
	decl/redeclare.h) echo "declares g() and g(int, char), which C23 compilers refuse" ;;
	decl/functions.h) echo "defines no body for its static function" ;;
	esac
}

tmp=$(mktemp -d "${TMPDIR:-/tmp}/cparse-abi.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
pass=0
fail=0
skipped=0

for dir in decl layout const; do
	for c in "$root/test/cparse/$dir"/*.h; do
		rel=$dir/${c##*/}
		first=$(head -n 1 "$c")
		args=${first#"// gyr: cparse"}
		case " $args " in *" -E "* | *" --deps "* | *" --asserts "* | *" --skipped "*) continue ;; esac
		why=$(skip_case "$rel")
		if [ -n "$why" ]; then
			echo "skip $rel: $why"
			skipped=$((skipped + 1))
			continue
		fi
		case $args in
		*"--abi avr"* | *"--target attiny85"* | *"--target atmega328p"*)
			cc="$CLANG --target=avr -ffreestanding"
			[ -n "${AVR_GCC:-}" ] && cc="$AVR_GCC -mmcu=attiny85"
			;;
		*"--abi arm"* | *"--target rp2040"*) cc="$ARM_GCC -mcpu=cortex-m0plus -mthumb" ;;
		*"--target rp2350"*) cc="$ARM_GCC -mcpu=cortex-m33 -mthumb" ;;
		*"--abi rv32"*) cc="$CLANG --target=riscv32-unknown-elf -march=rv32imc -mabi=ilp32 -ffreestanding" ;;
		*) cc="$CLANG --target=mipsel-unknown-linux-gnu -ffreestanding" ;;
		esac
		if ! command -v "${cc%% *}" >/dev/null 2>&1; then
			echo "skip $rel: no ${cc%% *}"
			skipped=$((skipped + 1))
			continue
		fi
		{
			# the headers named before the case are read before it
			for a in $args; do
				case $a in *.h) echo "#include \"${c%/*}/$a\"" ;; esac
			done
			echo "#include \"$c\""
			# shellcheck disable=SC2086
			(cd "$root/test/cparse/$dir" && "$gyr" cparse $args --asserts "${c##*/}") || echo "#error gyr cparse failed"
		} >"$tmp/check.c"
		# shellcheck disable=SC2086
		case $cc in
		*--target=avr*)
			# clang's AVR long double is 4 bytes, avr-gcc's (since GCC 10) 8,
			# which is what the avr ABI here has: not checked against clang
			grep -v 'has_long_double' "$tmp/check.c" >"$tmp/check2.c" && mv "$tmp/check2.c" "$tmp/check.c"
			;;
		esac
		if $cc -std=gnu11 -w -fsyntax-only "$tmp/check.c" >"$tmp/err" 2>&1; then
			pass=$((pass + 1))
		else
			echo "FAIL $rel (${cc%% *}, $(grep -c _Static_assert "$tmp/check.c") assertions)"
			grep -E 'error' "$tmp/err" | head -n 12 | sed 's/^/  /'
			fail=$((fail + 1))
		fi
	done
done
echo "abi_check: $pass cases agree with the compilers, $fail differ, $skipped skipped"
[ "$fail" -eq 0 ]
