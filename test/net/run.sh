#!/bin/sh
# std.net's Done lines (docs/net.md §10, §11), measured:
#
#   - the stack's RAM, as `mote size` prints it for the echo server
#     (std/net/examples/echo.mt, [memory] net: 16 connections), is at most
#     30 KB (the plan's number, task 62), and the line and the image's
#     flash are locked in expected/echo.txt;
#   - the stack's own code in that example is within the package's [size]
#     budget (`mote size --driver std/net`); a program without [memory]
#     net gets four connections (default/); the ATmega328P is refused by
#     the package's tier;
#   - the echo server answers its own client over the loopback device, on
#     the full executor (echo.run.sim), and 4000 bytes come back right
#     over a loopback that loses every seventh frame (lossy/);
#   - the malformed frames (malformed/): no trap, the write hook silent
#     (built with --debug), and the stack still answers.
#
# Each locked output is compared with expected/NAME.txt (UPDATE=1 rewrites
# them). The runs' logs are locked without their times.
#
# usage: test/net/run.sh MOTE ROOT

set -u
mote=$1
root=$(cd "$2" && pwd)
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
dir=$root/test/net
exp=$dir/expected
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-net.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
LIMIT=30720

# locked NAME: $tmp/NAME.txt against expected/NAME.txt
locked() {
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/$1.txt" "$exp/$1.txt"
	elif ! cmp -s "$tmp/$1.txt" "$exp/$1.txt"; then
		echo "FAIL $1: output differs from expected/$1.txt"
		diff -u "$exp/$1.txt" "$tmp/$1.txt" | head -n 30 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
}

# logs NAME: the log lines of the run in $tmp/NAME.out, without their
# times, and its exit code
logs() {
	{
		awk '$1 == "log" { sub(/^log +[0-9.]+ /, "log "); print }' "$tmp/$1.out"
		echo "--- exit $2"
	} >"$tmp/$1.txt"
	locked "$1"
}

mkdir -p "$exp"

# the stack's RAM at 16 connections, and the example's flash
(cd "$root/std/net/examples" && "$mote" size echo.mt) >"$tmp/size.out" 2>&1
awk '$1 == "flash" { print "flash", $2 } $1 == "net" { print }' "$tmp/size.out" >"$tmp/echo.txt"
ram=$(awk '$1 == "net" { print $3; exit }' "$tmp/size.out")
conns=$(awk '$1 == "net" { for (i = 1; i < NF; i++) if ($(i + 1) == "connections") { print $i; exit } }' "$tmp/size.out")
if [ -z "$ram" ] || [ "$conns" != 16 ] || [ "$ram" -gt "$LIMIT" ]; then
	echo "FAIL the stack's RAM in echo.mt: ${ram:-?} bytes at ${conns:-?} connections, not at most $LIMIT at 16"
	sed 's/^/      /' "$tmp/size.out" | head -n 5
	fail=$((fail + 1))
else
	echo "echo.mt on the rp2350: the stack's RAM $ram bytes at 16 connections (at most $LIMIT); $(sed -n 1p "$tmp/echo.txt") bytes"
fi
locked echo

# without [memory] net: net.mem's own sizes, four connections
(cd "$dir/default" && "$mote" size default.mt) 2>&1 | awk '$1 == "net" { print }' >"$tmp/default.txt"
locked default

# on a part below Tier 2 the package's tier is the error (docs/deps.md §7)
printf '[target]\ndevice = "atmega328p"\n' >"$tmp/mote.toml"
printf 'use net\n\nfn main() {\n    net.init([2, 0, 0, 0, 0, 1])\n}\n' >"$tmp/tier.mt"
if (cd "$tmp" && "$mote" check tier.mt) >"$tmp/tier.out" 2>&1 ||
	! grep -q "package 'net' (tier 2) cannot be used on the atmega328p" "$tmp/tier.out"; then
	echo "FAIL std.net on the atmega328p: expected the package's tier to refuse it"
	sed 's/^/      /' "$tmp/tier.out" | head -n 5
	fail=$((fail + 1))
else
	echo "atmega328p: refused, the package is tier 2"
fi
rm -f "$tmp/mote.toml" "$tmp/tier.mt"

if "$mote" size --driver "$root/std/net" >"$tmp/driver.out" 2>&1; then
	echo "$(grep 'under budget' "$tmp/driver.out" | tr -s ' ')"
else
	echo "FAIL mote size --driver std/net:"
	sed 's/^/      /' "$tmp/driver.out" | head -n 8
	fail=$((fail + 1))
fi

# the echo server and its client over the loopback device
(cd "$root/std/net/examples" && "$mote" sim echo.mt echo.run.sim) >"$tmp/echo.run.out" 2>&1
logs echo.run $?

# 4000 bytes over a loopback that loses every seventh frame
printf 'until 20s\nexpect stop sleep\n' >"$tmp/lossy.sim"
(cd "$dir/lossy" && "$mote" sim lossy.mt "$tmp/lossy.sim") >"$tmp/lossy.run.out" 2>&1
logs lossy.run $?

# the malformed frames, with the write hook's side table of a debug build
cp "$dir/malformed/malformed.mt" "$dir/malformed/mote.toml" "$tmp/"
printf 'until 60s\n' >"$tmp/malformed.run.sim"
if (cd "$tmp" && "$mote" build malformed.mt --sim --debug -o malformed.hex >build.out 2>&1); then
	(cd "$tmp" && "$mote" sim malformed.hex malformed.run.sim --target rp2350) >"$tmp/malformed.run.out" 2>&1
	code=$?
	if grep -q 'hits region' "$tmp/malformed.run.out"; then
		echo "FAIL malformed.mt: the write hook fired:"
		grep 'hits' "$tmp/malformed.run.out" | head -n 3 | sed 's/^/      /'
		fail=$((fail + 1))
	elif [ ! -s "$tmp/malformed.regions" ]; then
		echo "FAIL malformed.mt: the debug build wrote no side table"
		fail=$((fail + 1))
	else
		echo "malformed.mt: $(awk '$1 == "log" && /fed so far/ { n = $(NF - 4) } END { print n }' "$tmp/malformed.run.out") damaged frames, no trap, write hook silent (--debug)"
	fi
	logs malformed.run $code
else
	echo "FAIL malformed.mt did not build with --debug:"
	sed 's/^/      /' "$tmp/build.out" | head -n 8
	fail=$((fail + 1))
fi

if [ "$fail" -ne 0 ]; then
	echo "test/net: $fail failed"
	exit 1
fi
echo "test/net: ok"
