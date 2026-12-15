#!/bin/sh
# Builds the C side of test/export (docs/export.md §8) once, with
# arm-none-eabi-gcc for the RP2040 and the RP2350, and with Homebrew LLVM
# (clang --target=riscv32, ld.lld) for the RV32 test parts rv32full (ilp32)
# and rv32e (ilp32e); not part of the suite, whose scripts use what this
# commits:
#
#   PART/libcrc.a, PART/crc.h   gyr build --lib of ../crc.gyr, as linked here
#   PART/blink.o, PART/start.o  blink.c and start.S (start.rv32.S) compiled for
#                               the part's core
#   PART/blink.hex              the program linked by arm-none-eabi-ld with
#                               PART.ld (ld.lld with rv32.ld)
#   rp2040/boot2.bin            the second stage: the first 256 bytes of a Gyr image
#
# usage: test/export/c/build.sh [GYR [PART…]]   (GYR: default build/gyr of the
# tree; PART: default all four; LLVM, LLD as test/link/fixtures/build.sh's)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${1:-$root/build/gyr}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
[ $# -gt 0 ] && shift
parts=${*:-rp2040 rp2350 rv32full rv32e}
gcc=${ARM_GCC:-arm-none-eabi-gcc}
objcopy=${ARM_OBJCOPY:-arm-none-eabi-objcopy}
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
LLD=${LLD:-$LLVM/ld.lld}
[ -x "$LLD" ] || LLD=$(command -v ld.lld) || LLD=ld.lld
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-export.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

printf 'fn main() -> never { loop {} }\n' > "$tmp/triv.gyr"
for part in $parts; do
	out=$here/$part
	mkdir -p "$out"
	case $part in rv32*)
		if [ $part = rv32e ]; then march="-march=rv32ec -mabi=ilp32e"; else march="-march=rv32imac -mabi=ilp32"; fi
		cc="$LLVM/clang --target=riscv32-unknown-elf $march"
		(cd "$out" && "$gyr" build --lib "$root/test/export/crc.gyr" --target $part -o libcrc.a > /dev/null)
		# shellcheck disable=SC2086
		$cc -Os -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -Werror -DRV32 -I"$out" \
			-c "$here/blink.c" -o "$out/blink.o"
		# shellcheck disable=SC2086
		$cc -c "$here/start.rv32.S" -o "$out/start.o"
		"$LLD" -T "$here/rv32.ld" -o "$tmp/blink.elf" "$out/start.o" "$out/blink.o" "$out/libcrc.a"
		"$LLVM/llvm-objcopy" -O ihex "$tmp/blink.elf" "$out/blink.hex"
		echo "$part: $(wc -c < "$out/blink.hex" | tr -d ' ') bytes of blink.hex"
		continue
	esac
	if [ $part = rp2040 ]; then
		cpu="-mcpu=cortex-m0plus"
		def=
		"$gyr" build "$tmp/triv.gyr" --target rp2040 -o "$tmp/triv.bin" --strip > /dev/null
		head -c 256 "$tmp/triv.bin" > "$out/boot2.bin"
	else
		cpu="-mcpu=cortex-m33 -mfloat-abi=soft"
		def=-DRP2350
	fi
	(cd "$out" && "$gyr" build --lib "$root/test/export/crc.gyr" --target $part -o libcrc.a > /dev/null)
	flags="$cpu -mthumb -Os -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -Werror $def"
	# shellcheck disable=SC2086
	"$gcc" $flags -I"$out" -c "$here/blink.c" -o "$out/blink.o"
	# shellcheck disable=SC2086
	(cd "$out" && "$gcc" $flags -c "$here/start.S" -o "$out/start.o")
	# shellcheck disable=SC2086
	"$gcc" $flags -T "$here/$part.ld" -o "$tmp/blink.elf" "$out/start.o" "$out/blink.o" \
		"$out/libcrc.a" -Wl,--no-warn-rwx-segments
	"$objcopy" -O ihex "$tmp/blink.elf" "$out/blink.hex"
	echo "$part: $(wc -c < "$out/blink.hex" | tr -d ' ') bytes of blink.hex"
done
