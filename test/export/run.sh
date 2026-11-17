#!/bin/sh
# C-ABI export and mote build --lib (docs/export.md §8), for the RP2040
# and the RP2350:
#
#   lib      test/export/crc.mt built with --lib into a temporary directory:
#            the summary, the header, mote link --dump of the archive and the
#            listing, against expected/PART.lib.txt
#   relink   the archive linked again by our own linker (mote link, its map)
#            against expected/PART.relink.txt
#   mote     the archive in [c] archives of a temporary project whose test
#            calls the exports through extern "C" (mote test): Mote to C to
#            Mote, 0xCBF43926 for "123456789"
#   c        the C program c/blink.c, compiled once by arm-none-eabi-gcc
#            (c/PART/blink.o, start.o), linked with the fresh archive by mote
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
#   sh test/export/run.sh ./mote .
set -eu
mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
E=$root/test/export
tmp=$(mktemp -d "${TMPDIR:-/tmp}/moteexport.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
gcc=${ARM_GCC:-arm-none-eabi-gcc}
readelf=${ARM_READELF:-arm-none-eabi-readelf}
nm=${ARM_NM:-arm-none-eabi-nm}
have_gcc=0
command -v "$gcc" > /dev/null 2>&1 && command -v "$readelf" > /dev/null 2>&1 &&
	command -v "$nm" > /dev/null 2>&1 && have_gcc=1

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
	if (cd "$tmp" && "$mote" sim "$2" --target "$3" "$E/c/$3/blink.sim" --until 50ms) \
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

for part in rp2040 rp2350; do
	case $part in rp2040) isa=thumb ;; *) isa=thumb2 ;; esac
	d=$tmp/$part
	mkdir -p "$d"
	# lib: the archive, the header, the dumps
	if (cd "$d" && "$mote" build --lib "$E/crc.mt" --target $part -o libcrc.a --asm) \
		> "$d/lib.out" 2>&1; then
		{
			sed 's/^/| /' "$d/lib.out"
			echo "--- crc.h"
			cat "$d/crc.h"
			echo "--- mote link --dump libcrc.a"
			(cd "$d" && "$mote" link --dump libcrc.a)
			echo "--- shapes.mt: mote build --lib"
			(cd "$d" && "$mote" build --lib "$E/shapes.mt" --target $part -o shapes.o)
			echo "--- shapes.h"
			cat "$d/shapes.h"
			echo "--- mote link --dump shapes.o"
			(cd "$d" && "$mote" link --dump shapes.o)
		} > "$d/lib.txt" 2>&1
		golden "$part lib" "$d/lib.txt" "$E/expected/$part.lib.txt"
	else
		echo "FAIL  $part lib: mote build --lib" >&2
		sed 's/^/      /' "$d/lib.out" >&2
		fail=1
		continue
	fi
	# relink: our own linker takes the archive back
	(cd "$d" && "$mote" link --isa $isa --want mote_crc32 --want mote_split libcrc.a) \
		> "$d/relink.txt" 2>&1 || true
	golden "$part relink" "$d/relink.txt" "$E/expected/$part.relink.txt"
	# mote: Mote calls the library through extern "C"
	mkdir -p "$d/proj/tests"
	cp "$d/libcrc.a" "$d/proj/"
	printf '[project]\nname = "calls_lib"\n\n[target]\ndevice = "%s"\n\n[c]\narchives = ["libcrc.a"]\n' \
		$part > "$d/proj/mote.toml"
	cp "$E/calls_lib.mt.in" "$d/proj/tests/crc.mt"
	if "$mote" test "$d/proj" > "$d/test.out" 2>&1 < /dev/null; then
		echo "ok    $part mote calls the library"
	else
		echo "FAIL  $part mote calls the library" >&2
		sed 's/^/      /' "$d/test.out" >&2
		fail=1
	fi
	# c: the committed C objects linked with the fresh archive by mote link,
	# twice: the regions first, then __data_* and __bss_* at their bounds
	# (.data's bytes are in the hex at their RAM address, as a debugger
	# loads them, so its copy is onto itself)
	objs="$E/c/$part/start.o $E/c/$part/blink.o $d/libcrc.a"
	defs="--define __stack_top=0x20020000"
	# shellcheck disable=SC2086
	"$mote" link --isa $isa --flash 0x10000000 --data 0x20000000 --want reset $defs \
		--define __data_load=0 --define __data_start=0 --define __data_end=0 \
		--define __bss_start=0 --define __bss_end=0 $objs > "$d/map1.txt"
	set -- $(region "$d/map1.txt" data) $(region "$d/map1.txt" bss)
	ds=$1 dn=$2 bs=$3 bn=$4
	de=$(printf '0x%x' $((ds + dn)))
	be=$(printf '0x%x' $((bs + bn)))
	# shellcheck disable=SC2086
	"$mote" link --isa $isa --flash 0x10000000 --data 0x20000000 --want reset $defs \
		--define __data_load=$ds --define __data_start=$ds --define __data_end=$de \
		--define __bss_start=$bs --define __bss_end=$be $objs -o "$d/blink_ml.hex" > /dev/null
	check_sim "$part C program linked by mote link" "$d/blink_ml.hex" $part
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
			"$nm" libcrc.a
		}) > "$d/readelf.txt" 2>&1
		golden "$part readelf and nm" "$d/readelf.txt" "$E/expected/$part.readelf.txt"
	else
		echo "skip  $part gcc: no $gcc, readelf and nm (docs/export.md §8)"
	fi
	# hw: the board script's dry run
	if sh "$root/test/hw/export.sh" --dry-run -P $part -m "$mote" > "$d/hw.out" 2>&1 < /dev/null; then
		echo "ok    $part test/hw/export.sh --dry-run"
	else
		echo "FAIL  $part test/hw/export.sh --dry-run" >&2
		sed 's/^/      /' "$d/hw.out" >&2
		fail=1
	fi
done
exit $fail
