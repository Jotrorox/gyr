#!/bin/sh
# A Gyr CRC exported to C on a Raspberry Pi Pico or Pico 2 (Phase 3 task
# 55's hardware step; docs/export.md §8): test/export/crc.gyr built with
# gyr build --lib, the C program test/export/c/blink.c compiled and linked
# against the archive by arm-none-eabi-gcc (with --dry-run and no such
# compiler: the committed objects, linked by gyr link), the image made a
# UF2 file of the part's family, copied to the boot ROM's drive by gyr
# flash; then the board must blink its LED (GPIO25) three times slowly when
# every result the C program read from the library is right (once when
# one is wrong), and then fast for ever: the trap hook C defines, reached
# by the library's checked division by zero. A yes is appended to
# test/hw/PART/export.board.log: a person's observation.
#
# --dry-run (test/export/run.sh runs it so): no board; the UF2 file's block
# table read back by gyr flash --dry-run, and the file run on the
# simulator with test/export/c/PART/blink.sh's expectations (the CRC-32 of
# "123456789" 0xCBF43926 among them).
#
# usage: test/hw/export.sh [--dry-run] [-P rp2040|rp2350] [-m GYR] [-d DRIVE] [-y]
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
gyr=${GYR:-$root/build/gyr}
part=rp2350
dry=0
yes=0
drive=
while [ $# -gt 0 ]; do
	case $1 in
	--dry-run) dry=1 ;;
	-P) part=$2; shift ;;
	-m) gyr=$2; shift ;;
	-d) drive=$2; shift ;;
	-y) yes=1 ;;
	*) echo "usage: $0 [--dry-run] [-P rp2040|rp2350] [-m GYR] [-d DRIVE] [-y]" >&2; exit 2 ;;
	esac
	shift
done
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $part in
rp2040) family=3834380118 isa=thumb cpu="-mcpu=cortex-m0plus" ;;   # 0xe48bff56
rp2350) family=3834380121 isa=thumb2 cpu="-mcpu=cortex-m33 -mfloat-abi=soft -DRP2350" ;;   # 0xe48bff59: Arm, secure
*) echo "export.sh: -P rp2040 or rp2350" >&2; exit 2 ;;
esac
C=$root/test/export/c
gcc=${ARM_GCC:-arm-none-eabi-gcc}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/export-hw.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2

# The library, fresh.
"$gyr" build --lib "$root/test/export/crc.gyr" --target $part -o libcrc.a || exit 1

# The program: compiled and linked by the cross compiler, or the committed
# objects linked by gyr link (.data's bytes appended to the flash, where
# the startup copies them from).
if command -v "$gcc" > /dev/null 2>&1; then
	[ $part = rp2040 ] && cp "$C/rp2040/boot2.bin" .
	board=-DBOARD   # waits an eye can see (blink.c); the simulator's run needs the short ones
	[ $dry = 1 ] && board=
	# shellcheck disable=SC2086
	"$gcc" $cpu -mthumb -Os -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -Werror $board -I. \
		-T "$C/$part.ld" -o blink.elf "$C/start.S" "$C/blink.c" libcrc.a \
		-Wl,--no-warn-rwx-segments || exit 1
	"${ARM_OBJCOPY:-arm-none-eabi-objcopy}" -O binary blink.elf blink.bin || exit 1
	how="compiled and linked by $gcc"
elif [ $dry = 1 ]; then
	objs="$C/$part/start.o $C/$part/blink.o libcrc.a"
	link() {   # extra arguments
		# shellcheck disable=SC2086
		"$gyr" link --isa $isa --flash 0x10000000 --data 0x20000000 --want reset \
			--define __stack_top=0x20020000 "$@" $objs
	}
	link --define __data_load=0 --define __data_start=0 --define __data_end=0 \
		--define __bss_start=0 --define __bss_end=0 > map.txt || exit 1
	region() { awk -v r="$1" '$1 == r && $2 ~ /^0x/ { print $2, $3; exit }' map.txt; }
	# shellcheck disable=SC2046
	set -- $(region flash) $(region data) $(region bss)
	load=$(printf '0x%x' $(( ($1 + $2 + 3) / 4 * 4 )))
	link --define __data_load=$load --define __data_start=$3 \
		--define __data_end=$(printf '0x%x' $(($3 + $4))) --define __bss_start=$5 \
		--define __bss_end=$(printf '0x%x' $(($5 + $6))) --flash-out flash.bin \
		--data-out data.bin > /dev/null || exit 1
	pad=$(( ($2 + 3) / 4 * 4 - $2 ))
	{ cat flash.bin; head -c $pad /dev/zero; cat data.bin; } > blink.bin
	how="the committed objects linked by gyr link (no $gcc)"
else
	echo "export.sh: no $gcc to build the C program (use --dry-run without one)" >&2
	exit 1
fi

# The UF2 file: 256 bytes a block from the start of flash.
n=$(wc -c < blink.bin | tr -d ' ')
od -An -v -tu1 blink.bin | awk -v fam=$family -v n="$n" '
function w32(v,   i) { for (i = 0; i < 4; i++) { printf "\\%03o", v % 256; v = int(v / 256) } }
{ for (i = 1; i <= NF; i++) b[c++] = $i }
END {
	nb = int((n + 255) / 256)
	for (k = 0; k < nb; k++) {
		w32(171066965); w32(2656915799); w32(8192)      # magics, the family flag
		w32(268435456 + 256 * k); w32(256); w32(k); w32(nb); w32(fam)
		for (i = 0; i < 256; i++) { j = k * 256 + i; printf "\\%03o", (j < c) ? b[j] : 0 }
		for (i = 0; i < 220; i++) printf "\\000"
		w32(179400496)                                  # the final magic
	}
}' > uf2.esc
# shellcheck disable=SC2059
printf "$(cat uf2.esc)" > blink.uf2
echo "export.sh: blink.uf2 for the $part, $n bytes of flash, $how"

if [ $dry = 1 ]; then
	"$gyr" flash blink.uf2 --dry-run || exit 1
	"$gyr" sim blink.uf2 --target $part "$C/$part/blink.sim" --until 50ms > sim.out 2>&1 < /dev/null
	rc=$?
	cat sim.out
	[ $rc = 0 ] && grep -q '^expect    4 met$' sim.out || { echo "export.sh: the simulator's run failed" >&2; exit 1; }
	echo "export.sh: the dry run passed (no board: the board run is still to do)"
	exit 0
fi

if ! "$gyr" flash blink.uf2 ${drive:+--drive "$drive"} > out 2>&1; then
	cat out
	echo "export.sh: gyr flash failed (is the board in BOOTSEL mode, its drive mounted?)" >&2
	exit 1
fi
cat out
cat <<'EOF'

The board rebooted into the C program. Its LED (GPIO25) must blink three
times slowly (every value the C program read from the Gyr library right:
the CRC-32 of "123456789" is 0xCBF43926), then fast for ever (the C
program's gyr_trap, reached through the library's division by zero).

EOF
if [ $yes = 0 ]; then
	printf 'Did it blink three times, then fast? [y/N] '
	read -r answer
	case $answer in y | Y | yes) ;; *) echo "export.sh: not logged"; exit 1 ;; esac
fi
log=$here/$part/export.board.log
{
	echo "# test/hw/export.sh -P $part, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$gyr" --version 2>/dev/null | head -n 1)"
	echo "$how; $n bytes of flash"
	echo "observed: three slow blinks, then fast blinking (all results right, the trap hook reached)"
} >> "$log"
echo "export.sh: logged to $log"
