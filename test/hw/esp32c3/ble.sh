#!/bin/sh
# mote-temp advertising on an ESP32-C3 SuperMini (Phase 3 task 60's board
# step; docs/blob_osi.md §7, §9): drivers.ble's example
# std/drivers/ble/examples/advertise.mt, the controller linked behind the
# blob OS layer, flashed through the ROM loader; then a phone's BLE
# scanner (nRF Connect, LightBlue, …) must list "mote-temp" with
# manufacturer data of company 0xFFFF whose two bytes count up once a
# second. The script asks; a yes is appended to
# test/hw/esp32c3/ble.board.log with the image's size: a person's
# observation, which is what a scanner's list gives.
#
# --dry-run (in the suite): no board. The example type-checks, its link
# resolves with no symbol left undefined (mote ir --after reach links the
# C objects, docs/cabi.md §5), the image is built when the backend can
# (the C3's #[isr] needs Phase 3 task 56b; until then the refusal is
# printed), and the steps of the board run are printed; nothing is
# logged.
#
# usage: test/hw/esp32c3/ble.sh [-p PORT] [-y] [-l LOG] [--dry-run]
#        (MOTE: the mote binary, default ./mote)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
ex=$root/std/drivers/ble/examples
log=
port=
yes=0
dry=0
while [ $# -gt 0 ]; do
	case $1 in
	-p) port=$2; shift ;;
	-l) log=$2; shift ;;
	-y) yes=1 ;;
	--dry-run) dry=1 ;;
	*) echo "usage: $0 [-p PORT] [-y] [-l LOG] [--dry-run]" >&2; exit 2 ;;
	esac
	shift
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/esp32c3-ble.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
cd "$ex" || exit 2
if ! "$mote" check --std "$root/std" advertise.mt >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "FAIL  ble: the example does not type-check" >&2
	exit 1
fi
echo "ok    ble: advertise.mt type-checks"
if ! "$mote" ir --std "$root/std" --after reach advertise.mt >/dev/null 2>"$tmp/err"; then
	cat "$tmp/err"
	echo "FAIL  ble: the controller's link does not resolve" >&2
	exit 1
fi
echo "ok    ble: the link resolves (libbtdm_app.a, libphy.a, libbtbb.a, libesp_osi.a, the ROM's symbols)"
built=0
if "$mote" build --std "$root/std" advertise.mt -o "$tmp/advertise.bin" >"$tmp/out" 2>&1; then
	built=1
	echo "ok    ble: built, $(wc -c <"$tmp/advertise.bin" | tr -d ' ') bytes"
elif grep -q 'does not route yet' "$tmp/out"; then
	echo "open  ble: the image is not built yet: the RV32 backend does not route the C3's interrupts (task 56b)"
else
	cat "$tmp/out"
	echo "FAIL  ble: the build fails" >&2
	exit 1
fi
if [ "$dry" -eq 1 ]; then
	echo "plan  ble: mote flash ${port:+--port $port }advertise.mt; scan for mote-temp (company 0xFFFF, a counter)"
	exit 0
fi
[ "$built" -eq 1 ] || { echo "ble.sh: nothing to flash yet" >&2; exit 1; }
[ -n "$log" ] || log=$here/ble.board.log
if ! "$mote" flash --std "$root/std" ${port:+--port "$port"} advertise.mt >"$tmp/flash" 2>&1; then
	cat "$tmp/flash"
	exit 1
fi
cat "$tmp/flash"
echo "Does a BLE scanner list mote-temp, its manufacturer data counting up? [y/N]"
if [ "$yes" -eq 1 ]; then
	ans=y
else
	read -r ans
fi
case $ans in
y | Y | yes)
	{
		echo "# $(date -u +%Y-%m-%dT%H:%M:%SZ) mote-temp seen by a scanner"
		cat "$tmp/flash"
	} >>"$log"
	echo "logged to $log"
	;;
*) echo "not seen: nothing logged" >&2; exit 1 ;;
esac
