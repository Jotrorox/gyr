#!/bin/sh
# gyr-temp advertising on an ESP32-C3 SuperMini (Phase 3 task 60's board
# step; docs/blob_osi.md §7, §9): drivers.ble's example
# std/drivers/ble/examples/advertise.gyr, the controller linked behind the
# blob OS layer, flashed through the ROM loader as a project in a
# temporary directory (bootloader, partition table); then a BLE
# scanner (nRF Connect, LightBlue, …) must list "gyr-temp" with
# manufacturer data of company 0xFFFF whose two bytes count up once a
# second. The script asks; a yes is appended to
# test/hw/esp32c3/ble.board.log with the image's size: a person's
# observation, which is what a scanner's list gives.
#
# --dry-run (in the suite): no board. The example type-checks, its link
# resolves with no symbol left undefined (gyr ir --after reach links the
# C objects, docs/cabi.md §5), the image is built when the backend can
# (the C3's #[isr] needs Phase 3 task 56b; until then the refusal is
# printed), and the steps of the board run are printed; nothing is
# logged.
#
# usage: test/hw/esp32c3/ble.sh [-p PORT] [-y] [-l LOG] [--dry-run]
#        (GYR: the gyr binary, default build/gyr)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${GYR:-$root/build/gyr}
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
if ! "$gyr" check --std "$root/std" advertise.gyr >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "FAIL  ble: the example does not type-check" >&2
	exit 1
fi
echo "ok    ble: advertise.gyr type-checks"
if ! "$gyr" ir --std "$root/std" --after reach advertise.gyr >/dev/null 2>"$tmp/err"; then
	cat "$tmp/err"
	echo "FAIL  ble: the controller's link does not resolve" >&2
	exit 1
fi
echo "ok    ble: the link resolves (libbtdm_app.a, libphy.a, libbtbb.a, libesp_osi.a, the ROM's symbols)"
built=0
if "$gyr" build --std "$root/std" advertise.gyr -o "$tmp/advertise.bin" >"$tmp/out" 2>&1; then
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
	echo "plan  ble: gyr flash ${port:+--port $port }a project of advertise.gyr (bootloader, partition table); scan for gyr-temp (company 0xFFFF, a counter)"
	exit 0
fi
[ "$built" -eq 1 ] || { echo "ble.sh: nothing to flash yet" >&2; exit 1; }
[ -n "$log" ] || log=$here/ble.board.log
# The C3 is flashed with its second-stage bootloader and partition table,
# so from a project (docs/esp.md §12): the example as src/main.gyr of one
# in the temporary directory, its gyr.toml the example's with the paths
# made relative to there (a blob is named relative to its project), the
# bootloader declared, and [flash] and [esp] as test/hw/esp32c3/gyr_blink's.
# The build's files land in the temporary directory too.
proj=$tmp/advertise
mkdir -p "$proj/src" || exit 2
cp "$ex/advertise.gyr" "$proj/src/main.gyr" || exit 2
up=$(cd "$proj" && pwd -P | sed 's#[^/][^/]*#..#g; s#^/##')
awk -v r="$up$root/" -v boot="$up$root/vendor/esp32c3/bootloader.bin" '
	{ gsub(/"\.\.\/\.\.\/\.\.\/\.\.\//, "\"" r); print }
	/^\[c\]$/ { print "blobs = [\"" boot "\"]" }
	END { print ""; print "[flash]"; print "programmer = \"esp\""; print ""; print "[esp]"
	      print "flash_mode = \"dio\""; print "flash_freq = \"80m\""; print "flash_size = \"4MB\"" }
' "$ex/gyr.toml" >"$proj/gyr.toml" || exit 2
if ! (cd "$tmp" && "$gyr" flash --std "$root/std" ${port:+--port "$port"} "$proj") >"$tmp/flash" 2>&1; then
	cat "$tmp/flash"
	exit 1
fi
cat "$tmp/flash"
echo "Does a BLE scanner list gyr-temp, its manufacturer data counting up? [y/N]"
if [ "$yes" -eq 1 ]; then
	ans=y
else
	read -r ans
fi
case $ans in
y | Y | yes)
	{
		echo "# $(date -u +%Y-%m-%dT%H:%M:%SZ) gyr-temp seen by a scanner"
		cat "$tmp/flash"
	} >>"$log"
	echo "logged to $log"
	;;
*) echo "not seen: nothing logged" >&2; exit 1 ;;
esac
