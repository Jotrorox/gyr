#!/bin/sh
# Blink on a Raspberry Pi Pico 2 in RISC-V mode, flashed by copy (Phase 3
# task 49's hardware step; test/hw/README.md, docs/flash.md §9): builds
# test/hw/rp2350-riscv/blink, copies blink.uf2 to the boot ROM's RP2350 drive
# and waits for the drive to go (the boot ROM reboots into the image),
# then says what the board must show and asks whether it does. A yes is
# appended to test/hw/rp2350-riscv/blink.board.log with the image's size and
# block table: a person's observation, which is all a blink can give.
#
# Hold BOOTSEL while plugging the Pico 2 in first: the drive must be
# mounted (found under /media, /run/media or /Volumes, or named with
# MOTE_DRIVE). Not part of the suite (test/uf2.sh runs it with -y on a fake
# drive).
#
# usage: test/hw/rp2350-riscv/blink.sh [-y] [-l LOG]   (MOTE: the mote binary, default ./mote)
#        -y: answer yes without asking (test/uf2.sh runs it so, on a fake drive)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
log=$here/blink.board.log
yes=0
while getopts yl: o; do
	case $o in
	y) yes=1 ;;
	l) log=$OPTARG ;;
	*) echo "usage: $0 [-y] [-l LOG]" >&2; exit 2 ;;
	esac
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/rp2350-riscv-blink.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2
if ! "$mote" flash "$root/test/hw/rp2350-riscv/blink" >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "blink.sh: mote flash failed (is the Pico 2 in BOOTSEL mode, its RP2350 drive mounted?)" >&2
	exit 1
fi
cat "$tmp/out"
cat <<'EOF'

The Pico 2 rebooted into blink. Its green LED (GPIO25, beside the USB
socket) must now blink: on 500 ms, off 500 ms, a full period of 1 s
(the 12 MHz crystal through the PLL to 150 MHz: far within what an eye
can tell). The boot ROM finds the image's IMAGE_DEF block, which says
RISC-V, and starts the Hazard3 cores at its entry point, within a few
milliseconds of the drive going away.
EOF
if [ "$yes" -eq 0 ]; then
	printf 'Does the LED blink like that? [y/N] '
	read -r answer
	case $answer in y | Y | yes) ;; *) echo "blink.sh: not logged"; exit 1 ;; esac
fi
{
	echo "# test/hw/rp2350-riscv/blink.sh, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$mote" --version 2>/dev/null | head -n 1)"
	grep '^flash \|^uf2 \|^  0x' "$tmp/out"
	echo "observed: the LED on GPIO25 blinks, 500 ms on, 500 ms off (the Hazard3 cores)"
} >>"$log"
echo "blink.sh: logged to $log"
