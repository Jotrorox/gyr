#!/bin/sh
# Task 62's Done lines on the simulator's network device (docs/sim_net.md
# §7), test/net/netclient.c the other station:
#
#   - the client builds with the compiler's warnings;
#   - host.gyr on the ESP32-C3, built with --debug (the write hook's side table loaded),
#     gets its address from the client's DHCP server, answers its pings,
#     echoes 1000 bytes on each of 32 connections established at once,
#     takes 60 s of the machine's time of malformed frames and answers a
#     ping and a connection after them: the client's "ok", the simulator's
#     report with no fault, no write-hook hit and "stop until"; and the
#     same on the RP2350's Hazard3 cores with a fuzz of 2 s;
#   - gyr size of host.gyr at 16 connections of 536 B each way: the net
#     line at most 30 720 bytes (the plan's 30 KB).
#
# fd (the default, in ./test/run.sh): the client and `gyr sim --net fd:3`
# over a socket pair, in lockstep with the machine's time, so the run is
# the same every time: its steps are locked in expected/fd.txt, without
# their times, which move with the code the compiler makes (UPDATE=1
# rewrites it and size.txt). The fuzz there is one frame every 10 ms of
# the 60 s (6000 frames, seed 1), which keeps the suite's run short; the
# tap run sends one every 5 ms of the wall clock's 60 s.
#
# tap (the CI job net-tap): Linux, /dev/net/tun, and root or `sudo -n` for
# `ip tuntap` and the client's packet socket; elsewhere it says why it
# skips and exits 0, as test/deps.sh does without git (GYR_TAP_REQUIRED=1,
# CI's: a failure). The simulated part is then a station on the TAP
# interface gyr62, paced to the wall clock.
#
# usage: test/net/host/run.sh GYR ROOT [fd|tap]

set -u
gyr=$1
root=$(cd "$2" && pwd)
mode=${3:-fd}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
dir=$root/test/net/host
exp=$dir/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-nethost.XXXXXX") || exit 2
. "$root/test/timeout.sh"
TAP=gyr62
SUDO=
cleanup() {
	if [ "$mode" = tap ] && [ -n "${made_tap:-}" ]; then
		$SUDO ip link delete "$TAP" 2>/dev/null
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
fail=0
LIMIT=30720

skip() {
	if [ "${GYR_TAP_REQUIRED:-0}" = 1 ]; then
		echo "FAIL test/net/host tap: $1 (GYR_TAP_REQUIRED=1)"
		exit 1
	fi
	echo "test/net/host tap: skipped: $1"
	exit 0
}

if [ "$mode" = tap ]; then
	[ "$(uname -s)" = Linux ] || skip "the TAP run needs Linux (/dev/net/tun); this is $(uname -s)"
	[ -c /dev/net/tun ] || skip "no /dev/net/tun"
	command -v ip >/dev/null 2>&1 || skip "no ip(8) to make the TAP interface"
	if [ "$(id -u)" != 0 ]; then
		sudo -n true 2>/dev/null || skip "making a TAP interface needs root or sudo -n"
		SUDO="sudo -n"
	fi
elif [ "$mode" != fd ]; then
	echo "usage: test/net/host/run.sh GYR ROOT [fd|tap]" >&2
	exit 2
fi

# locked NAME: $tmp/NAME.txt against expected/NAME.txt
locked() {
	if [ "${UPDATE:-0}" = 1 ]; then
		mkdir -p "$exp"
		cp "$tmp/$1.txt" "$exp/$1.txt"
	elif ! cmp -s "$tmp/$1.txt" "$exp/$1.txt"; then
		echo "FAIL $1: output differs from expected/$1.txt"
		diff -u "$exp/$1.txt" "$tmp/$1.txt" | head -n 30 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
}

# the client
client=$tmp/netclient
if ! ${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wstrict-prototypes \
	-Wmissing-prototypes -Wformat=2 -Wvla -O2 -o "$client" "$root/test/net/netclient.c" >"$tmp/cc.out" 2>&1; then
	echo "FAIL netclient.c does not build with the warnings:"
	sed 's/^/      /' "$tmp/cc.out" | head -n 20
	exit 1
fi
echo "netclient.c: builds with the warnings"

# the program, with the write hook's side table
cp "$dir/host.gyr" "$dir/gyr.toml" "$tmp/"
if ! (cd "$tmp" && "$gyr" build host.gyr --sim --debug -o host.hex >build.out 2>&1) || [ ! -s "$tmp/host.regions" ]; then
	echo "FAIL host.gyr did not build with --debug (or wrote no side table):"
	sed 's/^/      /' "$tmp/build.out" | head -n 10
	exit 1
fi

# check NAME [NOTE]: the client's and the simulator's lines of $tmp/NAME.out
check() {
	o=$tmp/$1.out
	if ! grep -q '^client ok$' "$o"; then
		echo "FAIL $1: the client did not finish:"
		grep '^client' "$o" | tail -n 12 | sed 's/^/      /'
		grep -v '^client' "$o" | head -n 20 | sed 's/^/      /'
		fail=$((fail + 1))
	elif grep -Eq '^fault|hits region|^error' "$o"; then
		echo "FAIL $1: a trap, a fault or a write-hook hit:"
		grep -E '^fault|hits|^error' "$o" | head -n 5 | sed 's/^/      /'
		fail=$((fail + 1))
	elif ! grep -Eq '^stop +until( \(asleep, wfi\))?$' "$o" || ! grep -q '^log .* address 10\.62\.0\.2$' "$o"; then
		echo "FAIL $1: the run did not end at the client's word, or logged no address:"
		grep -E '^stop|^log' "$o" | head -n 5 | sed 's/^/      /'
		fail=$((fail + 1))
	else
		grep -E '^client .*(fuzz|tcp|after)' "$o" | sed 's/^client *[0-9.]* s  /  /'
		echo "$1: ok, no trap, no fault${2:+, }${2:-}; $(grep '^NET' "$o" | tr -s ' ')"
	fi
}

if [ "$mode" = fd ]; then
	(cd "$tmp" && bounded 600 "$client" -f 60 -p 10 fd -- "$gyr" sim host.hex --target esp32c3 \
		--net fd:3) >"$tmp/fd.out" 2>&1
	check fd "the write hook silent (--debug)"
	# the same program on the RP2350's Hazard3 cores, with a short fuzz
	mkdir -p "$tmp/rp2350"
	cp "$dir/host.gyr" "$tmp/rp2350/"
	sed 's/^device = .*/device = "rp2350"\narch = "riscv"/' "$dir/gyr.toml" >"$tmp/rp2350/gyr.toml"
	(cd "$tmp/rp2350" && bounded 300 "$client" -f 2 -p 10 fd -- "$gyr" sim host.gyr --net fd:3) \
		>"$tmp/rp2350.out" 2>&1
	check rp2350
	# the steps as they are every time, without their times (which move
	# with the code the compiler makes), and the address the program logged
	{
		grep '^client ' "$tmp/fd.out" | grep -v ' frames from the device' | sed 's/^client *[0-9.]* s  /client  /'
		awk '$1 == "log" && / address / { sub(/^log +[0-9.]+ /, "log "); print }' "$tmp/fd.out"
	} >"$tmp/fd.txt"
	locked fd
else
	$SUDO ip tuntap add dev "$TAP" mode tap user "$(id -un)" && made_tap=1
	[ -n "${made_tap:-}" ] || { echo "FAIL could not make the TAP interface $TAP"; exit 1; }
	(cd "$tmp" && exec "$gyr" sim host.hex --target esp32c3 --net "tap:$TAP" --until 600s) >"$tmp/sim.out" 2>&1 &
	sim=$!
	(cd "$tmp" && bounded 300 $SUDO "$client" -f 60 -p 5 tap "$TAP") >"$tmp/client.out" 2>&1
	reap "$sim" 60
	cat "$tmp/client.out" "$tmp/sim.out" >"$tmp/tap.out"
	check tap "the write hook silent (--debug)"
fi

# the stack's RAM at 16 connections of 536 B, the plan's line, on the ESP32-C3
sed 's/^net = .*/net = { connections = 16, rx = "536 B", tx = "536 B" }/' "$dir/gyr.toml" >"$tmp/gyr.toml"
(cd "$tmp" && "$gyr" size host.gyr) >"$tmp/size.out" 2>&1
awk '$1 == "net" { print }' "$tmp/size.out" >"$tmp/size.txt"
ram=$(awk '$1 == "net" { print $3; exit }' "$tmp/size.out")
conns=$(awk '$1 == "net" { for (i = 1; i < NF; i++) if ($(i + 1) == "connections") { print $i; exit } }' "$tmp/size.out")
if [ -z "$ram" ] || [ "$conns" != 16 ] || [ "$ram" -gt "$LIMIT" ]; then
	echo "FAIL the stack's RAM in host.gyr: ${ram:-?} bytes at ${conns:-?} connections, not at most $LIMIT at 16"
	sed 's/^/      /' "$tmp/size.out" | head -n 5
	fail=$((fail + 1))
else
	echo "host.gyr on the esp32c3: the stack's RAM $ram bytes at 16 connections (at most $LIMIT)"
fi
locked size

if [ "$fail" -ne 0 ]; then
	echo "test/net/host $mode: $fail failed"
	exit 1
fi
echo "test/net/host $mode: ok"
