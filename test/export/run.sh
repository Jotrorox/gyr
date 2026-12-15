#!/bin/sh
# C-ABI export and gyr build --lib (docs/export.md §8), for the RP2040
# and the RP2350, and the RV32 test parts rv32full and rv32e (§7; with LLVM's
# clang, ld.lld, llvm-readelf and llvm-nm in place of the GNU Arm tools):
#
#   lib      test/export/crc.gyr built with --lib into a temporary directory:
#            the summary, the header, gyr link --dump of the archive and the
#            listing, against expected/PART.lib.txt
#   relink   the archive linked again by our own linker (gyr link, its map)
#            against expected/PART.relink.txt
#   gyr     the archive in [c] archives of a temporary project whose test
#            calls the exports through extern "C" (gyr test): Gyr to C to
#            Gyr, 0xCBF43926 for "123456789"
#   c        the C program c/blink.c, compiled once by arm-none-eabi-gcc
#            (c/PART/blink.o, start.o), linked with the fresh archive by gyr
#            link and run on the simulator with c/PART/blink.sim's
#            expectations (the committed c/PART/blink.hex, which
#            arm-none-eabi-ld linked, is a golden case of its own)
#   gcc      with arm-none-eabi-gcc (else skipped): blink.c compiled and
#            linked by it against the fresh archive and run the same way, and
#            arm-none-eabi-readelf and nm of the archive against
#            expected/PART.readelf.txt
#   hw       test/hw/export.sh --dry-run for the part (docs/hw.md)
#
# UPDATE=1 rewrites expected/.
#
#   sh test/export/run.sh build/gyr .
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
E=$root/test/export
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyrexport.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
gcc=${ARM_GCC:-arm-none-eabi-gcc}
readelf=${ARM_READELF:-arm-none-eabi-readelf}
nm=${ARM_NM:-arm-none-eabi-nm}
have_gcc=0
command -v "$gcc" > /dev/null 2>&1 && command -v "$readelf" > /dev/null 2>&1 &&
	command -v "$nm" > /dev/null 2>&1 && have_gcc=1
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
LLD=${LLD:-$LLVM/ld.lld}
[ -x "$LLD" ] || LLD=$(command -v ld.lld 2> /dev/null) || LLD=
have_llvm=0
[ -x "$LLVM/clang" ] && [ -x "$LLVM/llvm-readelf" ] && [ -x "$LLVM/llvm-nm" ] &&
	[ -x "$LLVM/llvm-objcopy" ] && [ -n "$LLD" ] && have_llvm=1

golden() {   # what, got, expected file
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$2" "$3"
		echo "ok    $1 (updated)"
	elif cmp -s "$2" "$3"; then
		echo "ok    $1"
	else
		echo "FAIL  $1: differs from $3" >&2
		diff "$3" "$2" | head -20 >&2 || true
		fail=1
	fi
}

check_sim() {   # what, hex, part
	if (cd "$tmp" && "$gyr" sim "$2" --target "$3" "$E/c/$3/blink.sim" --until 50ms) \
		> "$tmp/sim.out" 2>&1 < /dev/null && grep -q '^expect    4 met$' "$tmp/sim.out"; then
		echo "ok    $1"
	else
		echo "FAIL  $1" >&2
		sed 's/^/      /' "$tmp/sim.out" >&2
		fail=1
	fi
}

# The value of NAME in a link map's region lines: "  data  0x20000000  4 bytes".
region() {   # map, name -> "ADDR SIZE"
	awk -v r="$2" '$1 == r && $2 ~ /^0x/ { print $2, $3; exit }' "$1"
}

for part in rp2040 rp2350 rv32full rv32e; do
	case $part in rp2040) isa=thumb ;; rp2350) isa=thumb2 ;; *) isa=$part ;; esac
	case $part in rv32full) isa=rv32 ;; esac
	top=0x20020000 bound=
	case $part in rv32*) top=0x20000800 ;; esac
	[ $part = rv32e ] && bound='stack_bound = 512\n'   # 2 KB of SRAM (docs/cabi.md §7)
	d=$tmp/$part
	mkdir -p "$d"
	# lib: the archive, the header, the dumps
	if (cd "$d" && "$gyr" build --lib "$E/crc.gyr" --target $part -o libcrc.a --asm) \
		> "$d/lib.out" 2>&1; then
		{
			sed 's/^/| /' "$d/lib.out"
			echo "--- crc.h"
			cat "$d/crc.h"
			echo "--- gyr link --dump libcrc.a"
			(cd "$d" && "$gyr" link --dump libcrc.a)
			echo "--- shapes.gyr: gyr build --lib"
			shapes=$E/shapes.gyr
			if [ -n "$bound" ]; then   # its C call's bound from a project's [c]
				mkdir -p "$d/shapes"
				cp "$E/shapes.gyr" "$d/shapes/"
				printf '[project]\nname = "shapes"\n\n[target]\ndevice = "%s"\n\n[c]\n'"$bound" \
					$part > "$d/shapes/gyr.toml"
				shapes=$d/shapes/shapes.gyr
			fi
			(cd "$d" && "$gyr" build --lib "$shapes" --target $part -o shapes.o)
			echo "--- shapes.h"
			cat "$d/shapes.h"
			echo "--- gyr link --dump shapes.o"
			(cd "$d" && "$gyr" link --dump shapes.o)
		} > "$d/lib.txt" 2>&1
		golden "$part lib" "$d/lib.txt" "$E/expected/$part.lib.txt"
	else
		echo "FAIL  $part lib: gyr build --lib" >&2
		sed 's/^/      /' "$d/lib.out" >&2
		fail=1
		continue
	fi
	# relink: our own linker takes the archive back
	(cd "$d" && "$gyr" link --isa $isa --want gyr_crc32 --want gyr_split libcrc.a) \
		> "$d/relink.txt" 2>&1 || true
	golden "$part relink" "$d/relink.txt" "$E/expected/$part.relink.txt"
	# gyr: Gyr calls the library through extern "C"
	mkdir -p "$d/proj/tests"
	cp "$d/libcrc.a" "$d/proj/"
	printf '[project]\nname = "calls_lib"\n\n[target]\ndevice = "%s"\n\n[c]\narchives = ["libcrc.a"]\n'"$bound" \
		$part > "$d/proj/gyr.toml"
	cp "$E/calls_lib.gyr.in" "$d/proj/tests/crc.gyr"
	if "$gyr" test "$d/proj" > "$d/test.out" 2>&1 < /dev/null; then
		echo "ok    $part gyr calls the library"
	else
		echo "FAIL  $part gyr calls the library" >&2
		sed 's/^/      /' "$d/test.out" >&2
		fail=1
	fi
	# c: the committed C objects linked with the fresh archive by gyr link,
	# twice: the regions first, then __data_* and __bss_* at their bounds
	# (.data's bytes are in the hex at their RAM address, as a debugger
	# loads them, so its copy is onto itself)
	objs="$E/c/$part/start.o $E/c/$part/blink.o $d/libcrc.a"
	defs="--define __stack_top=$top"
	# shellcheck disable=SC2086
	"$gyr" link --isa $isa --flash 0x10000000 --data 0x20000000 --want reset $defs \
		--define __data_load=0 --define __data_start=0 --define __data_end=0 \
		--define __bss_start=0 --define __bss_end=0 $objs > "$d/map1.txt"
	set -- $(region "$d/map1.txt" data) $(region "$d/map1.txt" bss)
	ds=$1 dn=$2 bs=$3 bn=$4
	de=$(printf '0x%x' $((ds + dn)))
	be=$(printf '0x%x' $((bs + bn)))
	# shellcheck disable=SC2086
	"$gyr" link --isa $isa --flash 0x10000000 --data 0x20000000 --want reset $defs \
		--define __data_load=$ds --define __data_start=$ds --define __data_end=$de \
		--define __bss_start=$bs --define __bss_end=$be $objs -o "$d/blink_ml.hex" > /dev/null
	check_sim "$part C program linked by gyr link" "$d/blink_ml.hex" $part
	# llvm: the RV32 parts' cross compiler, clang and ld.lld, when there is one
	case $part in rv32*)
		if [ $have_llvm = 1 ]; then
			if [ $part = rv32e ]; then march="-march=rv32ec -mabi=ilp32e"; else march="-march=rv32imac -mabi=ilp32"; fi
			cc="$LLVM/clang --target=riscv32-unknown-elf $march"
			flags="-Os -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -Werror -DRV32"
			# shellcheck disable=SC2086
			(cd "$d" && $cc $flags -I. -c "$E/c/blink.c" -o blink_cc.o &&
				$cc -c "$E/c/start.rv32.S" -o start_cc.o &&
				"$LLD" -T "$E/c/rv32.ld" -o blink.elf start_cc.o blink_cc.o libcrc.a &&
				"$LLVM/llvm-objcopy" -O ihex blink.elf blink_cc.hex)
			check_sim "$part C program compiled by clang and linked by ld.lld" "$d/blink_cc.hex" $part
			hflags="-std=c11 -fsyntax-only -pedantic -ffreestanding -Wall -Wextra -Werror"
			# shellcheck disable=SC2086
			if (cd "$d" && $cc $hflags -x c crc.h && $cc $hflags -x c shapes.h &&
				$cc -nostdinc++ -ffreestanding -fsyntax-only -Wall -Wextra -Werror -x c++ shapes.h); then
				echo "ok    $part headers compile as C11 and C++"
			else
				echo "FAIL  $part headers compile as C11 and C++" >&2
				fail=1
			fi
			(cd "$d" && {
				"$LLVM/llvm-readelf" -h -S -s -r libcrc.a shapes.o
				echo "--- nm"
				LC_ALL=C "$LLVM/llvm-nm" libcrc.a
			}) > "$d/readelf.txt" 2>&1
			golden "$part llvm-readelf and llvm-nm" "$d/readelf.txt" "$E/expected/$part.readelf.txt"
		else
			echo "skip  $part llvm: no clang, ld.lld, llvm-readelf and llvm-nm in $LLVM (docs/export.md §8)"
		fi
		echo "skip  $part test/hw/export.sh: no RV32 board in the script yet (docs/export.md §7)"
		continue
	esac
	# gcc: the system cross compiler, when there is one
	if [ $have_gcc = 1 ]; then
		if [ $part = rp2040 ]; then
			flags="-mcpu=cortex-m0plus"
			cp "$E/c/rp2040/boot2.bin" "$d/"
		else
			flags="-mcpu=cortex-m33 -mfloat-abi=soft -DRP2350"
		fi
		flags="$flags -mthumb -Os -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -Werror"
		# shellcheck disable=SC2086
		(cd "$d" && "$gcc" $flags -I. -T "$E/c/$part.ld" -o blink.elf "$E/c/start.S" \
			"$E/c/blink.c" libcrc.a -Wl,--no-warn-rwx-segments &&
			"${ARM_OBJCOPY:-arm-none-eabi-objcopy}" -O ihex blink.elf blink_gcc.hex)
		check_sim "$part C program compiled and linked by $gcc" "$d/blink_gcc.hex" $part
		# the headers as C11 and as C++, with every warning an error
		hflags="$flags -std=c11 -fsyntax-only -pedantic"
		# shellcheck disable=SC2086
		if (cd "$d" && "$gcc" $hflags -x c crc.h && "$gcc" $hflags -x c shapes.h &&
			"${ARM_GXX:-arm-none-eabi-g++}" ${flags%%-Wall*} -ffreestanding -fsyntax-only -Wall \
				-Wextra -Werror -x c++ shapes.h); then
			echo "ok    $part headers compile as C11 and C++"
		else
			echo "FAIL  $part headers compile as C11 and C++" >&2
			fail=1
		fi
		(cd "$d" && {
			"$readelf" -h -S -s -r libcrc.a shapes.o
			echo "--- nm"
			# nm sorts by name in the locale's collation: the C locale's
			# byte order, as the golden holds it, whatever LANG says
			LC_ALL=C "$nm" libcrc.a
		}) > "$d/readelf.txt" 2>&1
		golden "$part readelf and nm" "$d/readelf.txt" "$E/expected/$part.readelf.txt"
	else
		echo "skip  $part gcc: no $gcc, readelf and nm (docs/export.md §8)"
	fi
	# hw: the board script's dry run
	if sh "$root/test/hw/export.sh" --dry-run -P $part -m "$gyr" > "$d/hw.out" 2>&1 < /dev/null; then
		echo "ok    $part test/hw/export.sh --dry-run"
	else
		echo "FAIL  $part test/hw/export.sh --dry-run" >&2
		sed 's/^/      /' "$d/hw.out" >&2
		fail=1
	fi
done
exit $fail
