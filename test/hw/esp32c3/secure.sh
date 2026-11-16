#!/bin/sh
# A signed image on an unfused ESP32-C3 SuperMini (Phase 3 task 67, step
# two's hardware evidence; docs/esp.md §13.9): mote flash --secure signs
# Espressif's second-stage bootloader and the blink image of
# test/hw/esp32c3/blink for Secure Boot V2, each with its signature
# sector, and flashes them with the partition table. An unfused chip
# verifies nothing: the board must boot the signed images exactly as it
# boots the unsigned ones of blink.sh, which is what this asks about. A
# yes is appended to test/hw/esp32c3/secure.board.log with the plan and
# the key's digest.
#
# NOTHING HERE BURNS AN EFUSE, and no command of mote can: the board
# stays unfused. The key is by default a copy of the suite's test key
# (test/crypto/test3072.pem, public on purpose): nothing trusts it, and
# no chip may ever be fused with its digest. -k names another.
#
# Not part of the suite, except with --dry-run: then the port is the fake
# ROM loader's (FAKE_ESP names test_esp), yes is answered, and what is
# logged says DRY RUN and never goes to secure.board.log.
#
# usage: test/hw/esp32c3/secure.sh [-p PORT] [-k KEY.pem] [-y] [-l LOG] [--dry-run]
#        (MOTE: the mote binary, default ./mote; the port: -p, MOTE_PORT, or
#        the only USB CDC port)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mote=${MOTE:-$root/mote}
log=
port=
key=
yes=0
dry=0
while [ $# -gt 0 ]; do
	case $1 in
	-p) port=$2; shift ;;
	-k) key=$2; shift ;;
	-l) log=$2; shift ;;
	-y) yes=1 ;;
	--dry-run) dry=1; yes=1 ;;
	*) echo "usage: $0 [-p PORT] [-k KEY.pem] [-y] [-l LOG] [--dry-run]" >&2; exit 2 ;;
	esac
	shift
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/esp32c3-secure.XXXXXX") || exit 2
fpid=
trap '[ -n "$fpid" ] && kill "$fpid" 2>/dev/null; rm -rf "$tmp"' EXIT
if [ -z "$key" ]; then
	# the test key, with the mode mote asks of a signing key
	cp "$root/test/crypto/test3072.pem" "$tmp/test3072.pem"
	chmod 600 "$tmp/test3072.pem"
	key=$tmp/test3072.pem
fi
# first the verify command: both images signed in memory, every block
# parsed and verified, the plan; no port is opened
if ! "$mote" flash --secure --key "$key" --dry-run "$here/blink" >"$tmp/plan" 2>&1; then
	cat "$tmp/plan"
	echo "secure.sh: mote flash --secure --dry-run failed: nothing was flashed" >&2
	exit 1
fi
[ "$(grep -c 'signature block 0: RSA-3072, key digest .*, verified' "$tmp/plan")" -eq 2 ] || {
	cat "$tmp/plan"
	echo "secure.sh: the dry run does not show the bootloader's and the application's signature verified" >&2
	exit 1
}
if [ "$dry" -eq 1 ]; then
	fake=${FAKE_ESP:-$root/build-sh/test_esp}
	[ -x "$fake" ] || { echo "secure.sh: --dry-run needs the fake ROM loader: FAKE_ESP=.../test_esp" >&2; exit 2; }
	[ -n "$log" ] || log=/dev/null
	: >"$tmp/lines"
	"$fake" --serve c3 --lines "$tmp/lines" >"$tmp/fake.out" 2>&1 &
	fpid=$!
	n=0
	while [ ! -s "$tmp/fake.out" ] && [ $n -lt 100 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	port=$(sed -n 1p "$tmp/fake.out")
	MOTE_ESP_LINES=$tmp/lines
	export MOTE_ESP_LINES
fi
[ -n "$log" ] || log=$here/secure.board.log
if ! "$mote" flash --secure --key "$key" ${port:+--port "$port"} "$here/blink" >"$tmp/out" 2>&1; then
	cat "$tmp/out"
	echo "secure.sh: mote flash --secure failed (is the board plugged in, its USB-Serial-JTAG port the one named?)" >&2
	exit 1
fi
cat "$tmp/out"
cat <<'EOF2'

The board was reset into the signed blink. It is not fused, so its ROM
and bootloader check no signature: its blue LED (GPIO8, beside the
antenna) must blink as it does after blink.sh, evenly, and keep blinking
for a minute. A board that does not boot here would mean the signature
sector or the padding disturbs an unfused chip.
EOF2
if [ "$yes" -eq 0 ]; then
	printf 'Does the LED blink like that? [y/N] '
	read -r answer
	case $answer in y | Y | yes) ;; *) echo "secure.sh: not logged"; exit 1 ;; esac
fi
{
	if [ "$dry" -eq 1 ]; then
		echo "# DRY RUN against the fake ROM loader, not a board: test/hw/esp32c3/secure.sh --dry-run"
	else
		echo "# test/hw/esp32c3/secure.sh, $(date -u '+%Y-%m-%dT%H:%M:%SZ'), $("$mote" --version 2>/dev/null | head -n 1)"
	fi
	grep '^blob \|^esp: \|^  0x\|^  signature ' "$tmp/out" | sed "s|$tmp/||"
	[ "$dry" -eq 1 ] || echo "observed: the LED on GPIO8 blinks; the chip is not fused"
} >>"$log"
echo "secure.sh: logged to $log"
