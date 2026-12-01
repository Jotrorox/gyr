#!/bin/sh
# Blink on a Seeed XIAO nRF52840 (Sense), flashed by copy (test/hw/README.md,
# docs/flash.md §9): builds test/hw/nrf52840/blink, copies blink.uf2 to the
# UF2 bootloader's XIAO-SENSE drive and waits for the drive to go (the
# bootloader starts the image at 0x27000), then says what the board must
# show and asks whether it does. A yes is appended to
# test/hw/nrf52840/blink.board.log with the image's size and block table:
# a person's observation, which is all a blink can give
# (test/hw/nrf52840/selftest.sh checks the board without one).
#
# Press the XIAO's reset twice first: the drive must be mounted (found
# under /media, /run/media or /Volumes, or named with GYR_DRIVE). Not part
# of the suite.
#
# usage: test/hw/nrf52840/blink.sh [-y] [-l LOG]   (GYR: the gyr binary, default build/gyr)
#        -y: answer yes without asking (test/uf2.sh runs it so, on a fake drive)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${GYR:-$root/build/gyr}
log=$here/blink.board.log
yes=0
while getopts yl: o; do
	case $o in
	y) yes=1 ;;
	l) log=$OPTARG ;;
	*) echo "usage: $0 [-y] [-l LOG]" >&2; exit 2 ;;
	esac
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/nrf52840-blink.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2
if ! "$gyr" flash "$root/test/hw/nrf52840/blink" >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "blink.sh: gyr flash failed (is the XIAO's XIAO-SENSE drive mounted? press reset twice)" >&2
	exit 1
fi
cat "$tmp/out"
cat <<'EOF2'

The XIAO started blink. The red of its RGB LED (P0.26, beside the USB
socket) must now blink: on 500 ms, off 500 ms, a full period of 1 s (a
counted delay at 64 MHz, the core's clock). Press reset twice to get the
XIAO-SENSE drive back.
EOF2
if [ "$yes" -eq 0 ]; then
	printf 'Does the LED blink like that? [y/N] '
	read -r answer
	case $answer in y | Y | yes) ;; *) echo "blink.sh: not logged"; exit 1 ;; esac
fi
{
	echo "# test/hw/nrf52840/blink.sh, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$gyr" --version 2>/dev/null | head -n 1)"
	grep '^flash \|^uf2 \|^  0x' "$tmp/out"
	echo "observed: the red LED on P0.26 blinks, 500 ms on, 500 ms off"
} >>"$log"
echo "blink.sh: logged to $log"
