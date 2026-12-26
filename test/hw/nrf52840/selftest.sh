#!/bin/sh
# The nRF52840's hardware self-test on a XIAO nRF52840 (Sense), checked
# without a probe or a person: builds and flashes test/hw/nrf52840/selftest,
# whose program checks the board (the crystal, the counted delay, the core
# clock, the FPU, the divider, LDREX/STREX under interrupts, timer.after,
# VTOR, pin edges and levels, I2C with the Sense's IMU), writes its record
# into the flash page at 0xE9000 and reboots into the UF2 bootloader
# (GPREGRET 0x57). The drive comes back by itself; its
# CURRENT.UF2 is the flash from 0x1000 to 0xEA000 (bootloader 0.6.1 leaves
# out its top 40 KB, the user data at 0xEA000..0xF4000), and the record is
# read from the block at 0xE9000, the last page the drive shows. A record
# whose checks all passed is appended to test/hw/nrf52840/selftest.board.log.
#
# The board's bootloader drive must be mounted first (press the board's
# reset twice): XIAO-SENSE under /Volumes, /media or /run/media, or named
# with GYR_DRIVE. Not part of the suite.
#
# usage: test/hw/nrf52840/selftest.sh [-n] [-l LOG]   (GYR: the gyr binary, default build/gyr)
#   -n: regular XIAO without an IMU. It can report the same Board-ID as
#       the Sense. The firmware probes the bus on both variants.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${GYR:-$root/build/gyr}
log=$here/selftest.board.log
want=4095
while getopts nl: o; do
	case $o in
	n) want=2047 ;;
	l) log=$OPTARG ;;
	*) echo "usage: $0 [-n] [-l LOG]" >&2; exit 2 ;;
	esac
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/nrf52840-selftest.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2

find_drive() {
	if [ -n "${GYR_DRIVE:-}" ]; then
		[ -d "$GYR_DRIVE" ] && echo "$GYR_DRIVE"
		return
	fi
	for d in /Volumes/XIAO-SENSE /media/*/XIAO-SENSE /run/media/*/XIAO-SENSE; do
		if [ -d "$d" ]; then
			echo "$d"
			return
		fi
	done
}

if ! "$gyr" flash "$root/test/hw/nrf52840/selftest" >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "selftest.sh: gyr flash failed (is the board's XIAO-SENSE drive mounted? press reset twice)" >&2
	exit 1
fi
cat "$tmp/out"

# the program runs about 0.2 s, the bootloader shows its drive a few seconds later
drive=
n=0
while [ $n -lt 60 ]; do
	drive=$(find_drive)
	[ -n "$drive" ] && [ -f "$drive/CURRENT.UF2" ] && break
	sleep 1
	n=$((n + 1))
done
if [ -z "$drive" ] || [ ! -f "$drive/CURRENT.UF2" ]; then
	echo "selftest.sh: the bootloader's drive did not come back within 60 s: the program did not reach" >&2
	echo "its reboot (it may have hung or trapped; press reset twice and run blink.sh)" >&2
	exit 1
fi
sleep 1
cp "$drive/CURRENT.UF2" "$tmp/current.uf2" || exit 1

# The block at 0xE9000: its target address at offset 12, its data at 32.
# CURRENT.UF2 is the flash from 0x1000 in 256-byte blocks, so it is block
# (0xE9000 - 0x1000) / 256; any other order is searched.
word_at() {   # FILE BLOCK OFFSET COUNT: COUNT words, as unsigned decimals
	dd if="$1" bs=512 skip="$2" count=1 2>/dev/null | od -A n -t u4 -j "$3" -N $((4 * $4)) 2>/dev/null
}
target=$((0xE9000))
blk=$(((target - 0x1000) / 256))
if [ "$(word_at "$tmp/current.uf2" $blk 12 1 | tr -d ' ')" != "$target" ]; then
	total=$(($(wc -c <"$tmp/current.uf2") / 512))
	blk=0
	while [ $blk -lt "$total" ] && [ "$(word_at "$tmp/current.uf2" $blk 12 1 | tr -d ' ')" != "$target" ]; do
		blk=$((blk + 1))
	done
	if [ $blk -ge "$total" ]; then
		echo "selftest.sh: CURRENT.UF2 has no block at 0x000E9000" >&2
		exit 1
	fi
fi
set -- $(word_at "$tmp/current.uf2" $blk 32 10)
if [ "$#" -ne 10 ]; then
	echo "selftest.sh: incomplete record at 0x000E9000" >&2
	exit 1
fi
mark=$1 flags=$2 spin=$3 cycles=$4 after=$5 isrs=$6 fval=$7 cpuid=$8 pins=$9 imu=${10}
if [ "$mark" != $((0x4E524631)) ]; then
	printf 'selftest.sh: no record at 0x000E9000 (word 0 is 0x%08x): the program did not write it\n' "$mark" >&2
	exit 1
fi
{
	printf 'selftest  checks 0x%03x of 0x%03x\n' "$flags" "$want"
	for b in 0:hfxo:'HFCLK from the 32 MHz crystal' 1:spin:'10.ms().spin() within 5 %' \
		2:clock:'core at 64 MHz within 1 % of the crystal' 3:fpu:'f32 on the FPU' \
		4:div:'signed divide and remainder' 5:atomic:'LDREX/STREX under interrupts' \
		6:after:'timer.after(100 ms) in 100..101 ms' 7:vtor:'VTOR 0x27000, interrupts taken' \
		8:edge:'four edges of D0 through GPIOTE' 9:level:'the low level of D1 through PORT' \
		10:nack:'I2C: nothing at 0x13' 11:imu:'I2C: the LSM6DS3TR-C is WHO_AM_I 0x6a'; do
		bit=${b%%:*} rest=${b#*:} name=${rest%%:*} what=${rest#*:}
		if [ $(((want >> bit) & 1)) -eq 0 ]; then
			printf '  %-6s skip regular XIAO without an IMU (-n)\n' "$name"
			continue
		fi
		if [ $(((flags >> bit) & 1)) -eq 1 ]; then r=pass; else r=FAIL; fi
		printf '  %-6s %-4s %s\n' "$name" "$r" "$what"
	done
	printf 'spin      10 ms counted delay: %s us of TIMER1\n' "$spin"
	printf 'clock     %s core cycles in 10000 us (%s.%02u MHz)\n' "$cycles" $((cycles / 10000)) $(((cycles % 10000) / 100))
	printf 'after     timer.after(100 ms): %s us\n' "$after"
	printf 'atomic    %s SysTick interrupts during 20000 adds\n' "$isrs"
	printf 'fpu       1.5 * 1.5 + 0.25 = %s / 1000\n' "$fval"
	printf 'cpuid     0x%08x\n' "$cpuid"
	printf 'pins      %s edges, %s low levels\n' $((pins & 255)) $((pins >> 8))
	if [ "$want" -eq 4095 ]; then
		printf 'imu       registers 0x0d..0x0f: 0x%02x 0x%02x 0x%02x, 0x0f alone: 0x%02x\n' \
			$((imu & 255)) $(((imu >> 8) & 255)) $(((imu >> 16) & 255)) $((imu >> 24))
	fi
} >"$tmp/report"
cat "$tmp/report"
if [ $((flags & want)) -ne "$want" ]; then
	echo "selftest.sh: a check failed" >&2
	exit 1
fi
{
	echo "# $(date -u +%Y-%m-%dT%H:%MZ), $(cat "$drive/INFO_UF2.TXT" | grep Board-ID | tr -d '\r')"
	cat "$tmp/report"
} >>"$log"
echo "selftest.sh: all required checks passed; appended to $log"
