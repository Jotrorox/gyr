#!/bin/sh
# The Phase 3 web-server gate on an ESP32-C3 (docs/wifi.md §9): the
# concept's web server, test/hw/esp32c3/web/web.gyr, joined to a WPA2-PSK
# network by wifi.join and serving port 80 over Gyr's own TCP/IP on the
# Wi-Fi driver's frames; 64 connections from the test client
# (test/hw/esp32c3/http_host.c, built here with cc) fetch / and /temp for
# ten minutes, every response checked, then the server's ten-second
# timeout is timed on each; the log is test/hw/esp32c3/http.log, which
# test/hw/check_http.sh checks.
#
# The board run (a SuperMini on its USB-Serial-JTAG port, an SHT40 on
# SDA GPIO5 and SCL GPIO6, a WPA2-PSK access point the host reaches):
#   1. web/ is made a project in a temporary directory (web.gyr as its
#      src/main.gyr, the bootloader and [flash]/[esp] as gyr_blink's) with
#      the network's name and passphrase in its wifi/ (GYR_WIFI_SSID,
#      GYR_WIFI_PSK: never in the tree), flashed with `gyr flash
#      --monitor`, and the console read until the server says `up A.B.C.D`;
#   2. http_host runs against that address, -n connections for -T
#      seconds, its lines into the log behind a header;
#   3. check_http.sh checks the log; the exit status is its.
#
# --dry-run, what the suite runs (no board, no radio):
#   1. web.gyr's and test/http/gate/net.gyr's serve lines are the same,
#      and so are their pages; web.gyr's Gyr code (gyr size's `gyr
#      code` line) is within bench/gates.txt's http line;
#   2. net.gyr (the same server alone, its address by DHCP) runs on the
#      C3's simulator on the simulator's network device (docs/sim_net.md
#      §8), test/net/netclient.c -H the other station: 64 connections over
#      the device, two rounds of both paths each, then the silence; its
#      lines are http.log's, and check_http.sh checks them (-m 1);
#   3. http_host builds with the compiler's warnings, runs against its own
#      stand-in for the board on 127.0.0.1 (the same page, the JSON,
#      keep-alive, ten seconds), and check_http.sh checks that log;
#   4. what the board run would do is printed.
#
# usage: test/hw/esp32c3/http.sh [--dry-run] [-p PORT] [-T SECONDS] [-n CONNS] [-l LOG] [-S SENSOR] [-i SDA,SCL]
#        -p PORT     the C3's USB-Serial-JTAG port (default GYR_PORT, else /dev/ttyACM0)
#        -T SECONDS  how long the client fetches (default 600)
#        -n CONNS    the connections (default 64)
#        -l LOG      the log (default test/hw/esp32c3/http.log)
#        -S SENSOR   the board's sensor: sht40 (default) or aht20 (the AHT20 +
#                    BMP280 breakout, docs/drivers.md §8: the same Dev,
#                    read_celsius and Error), put in the copy in place of sht40
#        -i SDA,SCL  its pins in the copy (default GPIO5,GPIO6, web.gyr's)
#        (GYR: the gyr binary, default build/gyr; CC: the C compiler, default cc)
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
gyr=${GYR:-$root/build/gyr}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
. "$root/test/timeout.sh"
dry=0
port=${GYR_PORT:-/dev/ttyACM0}
secs=600
conns=64
log=$here/http.log
sensor=sht40
pins=GPIO5,GPIO6
usage="usage: test/hw/esp32c3/http.sh [--dry-run] [-p PORT] [-T SECONDS] [-n CONNS] [-l LOG] [-S SENSOR] [-i SDA,SCL]"
if [ "${1:-}" = --dry-run ]; then
	dry=1
	shift
fi
while getopts p:T:n:l:S:i: o; do
	case $o in
	p) port=$OPTARG ;;
	T) secs=$OPTARG ;;
	n) conns=$OPTARG ;;
	l) log=$OPTARG ;;
	S) sensor=$OPTARG ;;
	i) pins=$OPTARG ;;
	*) echo "$usage" >&2; exit 2 ;;
	esac
done
case $sensor in
sht40 | aht20) ;;
*) echo "http.sh: -S takes sht40 or aht20" >&2; exit 2 ;;
esac
case $pins in
GPIO[0-9]*,GPIO[0-9]*) ;;
*) echo "http.sh: -i takes SDA,SCL as GPION,GPIOM" >&2; exit 2 ;;
esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyrhttp.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
web=$here/web
gate=$root/test/http/gate
fail=0
ok() { echo "ok    $*"; }
bad() { echo "FAIL  $*"; fail=1; }

# the two programs serve with the same lines, the same page
sed -n '/^\/\/ ---- serve:/,/^\/\/ ---- end serve/p' "$web/web.gyr" >"$tmp/a"
sed -n '/^\/\/ ---- serve:/,/^\/\/ ---- end serve/p' "$gate/net.gyr" >"$tmp/b"
if [ -s "$tmp/a" ] && cmp -s "$tmp/a" "$tmp/b"; then
	ok "web.gyr and test/http/gate/net.gyr serve with the same $(wc -l <"$tmp/a" | tr -d ' ') lines"
else
	bad "the serve lines of web.gyr and test/http/gate/net.gyr differ"
	diff "$tmp/a" "$tmp/b" | head -n 20
fi
# the Gyr code beside the blob (docs/link.md §8.1) against bench/gates.txt's
# http line, which only tightens (the plan's 12 KB is not met: docs/wifi.md §8)
if (cd "$web" && "$gyr" size --std "$root/std" web.gyr) >"$tmp/size" 2>"$tmp/err"; then
	code=$(awk '$1 == "gyr" && $2 == "code" { print $3 }' "$tmp/size")
	limit=$(awk '$1 == "http" { print $2 }' "$root/bench/gates.txt")
	if [ -z "$code" ] || [ -z "$limit" ]; then
		bad "no gyr code line, or no http line in bench/gates.txt"
	elif [ "$code" -gt "$limit" ]; then
		bad "$code bytes of Gyr code, more than bench/gates.txt's $limit"
	else
		ok "$code bytes of Gyr code beside the blob, within bench/gates.txt's $limit (the plan's line: 12288)"
	fi
else
	cat "$tmp/err"
	bad "gyr size web.gyr fails"
fi
# room for the client's connections in the board's program: serve's pool in
# web/gyr.toml's [memory] stacks (serve grew to 1008 bytes and left web.gyr
# two instances short of 64, which only the board showed, 2026-11-27)
if (cd "$web" && "$gyr" size --tasks --std "$root/std" web.gyr) >"$tmp/tasks" 2>"$tmp/err"; then
	n=$(sed -n 's/^task serve: .* up to \([0-9]*\) instances .*/\1/p' "$tmp/tasks")
	if [ -n "$n" ] && [ "$n" -ge "$conns" ]; then
		ok "web.gyr's serve pool holds $n instances, room for $conns connections"
	else
		bad "web.gyr's serve pool holds ${n:-no} instances, fewer than the $conns connections"
	fi
else
	cat "$tmp/err"
	bad "gyr size --tasks web.gyr fails"
fi
if cmp -s "$web/index.html" "$gate/index.html"; then
	ok "the same page, $(wc -c <"$web/index.html" | tr -d ' ') bytes"
else
	bad "web/index.html and test/http/gate/index.html differ"
fi

# http_host and netclient are POSIX programs (sockets, select)
case $(uname -s) in
MINGW* | MSYS* | CYGWIN*)
	echo "skip  http_host and netclient: POSIX programs, not built on Windows"
	exit $fail
	;;
esac

host=$tmp/http_host
if ${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wstrict-prototypes \
	-Wmissing-prototypes -Wformat=2 -Wvla -O2 -o "$host" "$here/http_host.c"; then
	ok "http_host builds with the warnings"
else
	bad "http_host does not build"
	exit 1
fi

if [ $dry = 1 ]; then
	# the same server on the C3's simulator, 64 connections over its
	# network device from netclient's own TCP
	nc=$tmp/netclient
	if ! ${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wstrict-prototypes \
		-Wmissing-prototypes -Wformat=2 -Wvla -O2 -o "$nc" "$root/test/net/netclient.c"; then
		bad "test/net/netclient.c does not build"
		exit 1
	fi
	printf 'i2c GPIO5 GPIO6\nsht40 0x44 25 50\n' >"$tmp/gate.sim"
	(cd "$gate" && bounded 900 "$nc" -H index.html -c 64 -r 2 -w 500 fd -- \
		"$gyr" sim net.gyr "$tmp/gate.sim" --net fd:3) >"$tmp/sim.out" 2>&1
	grep ' info  conn ' "$tmp/sim.out" >"$tmp/sim.log"
	if ! grep -q '^client ok$' "$tmp/sim.out" || grep -q '^fault\|write hook\|error:' "$tmp/sim.out" ||
		! grep -q '^stop      until$' "$tmp/sim.out"; then
		bad "netclient -H against test/http/gate/net.gyr on the simulator's network device"
		grep -v ' info  conn \|^  rom' "$tmp/sim.out" | tail -n 20
	elif sh "$root/test/hw/check_http.sh" -n 64 -m 1 "$tmp/sim.log" >"$tmp/check" 2>&1; then
		ok "the simulator's network device: $(head -n 1 "$tmp/check")"
	else
		bad "the simulator's log"
		cat "$tmp/check"
	fi
	# the client against its stand-in for the board
	"$host" serve 0 "$web/index.html" 30 >"$tmp/port" 2>&1 &
	sp=$!
	n=0
	while [ ! -s "$tmp/port" ] && [ $n -lt 50 ]; do
		sleep 0.1
		n=$((n + 1))
	done
	sport=$(sed -n 's/^port \([0-9]*\)$/\1/p' "$tmp/port")
	if [ -z "$sport" ]; then
		bad "http_host serve did not start"
		cat "$tmp/port"
	elif bounded 60 "$host" run 127.0.0.1 "$web/index.html" -n 64 -T 5 -p 500 -P "$sport" >"$tmp/fake.log"; then
		if sh "$root/test/hw/check_http.sh" -n 64 -m 4 "$tmp/fake.log" >"$tmp/check" 2>&1; then
			ok "the client against its stand-in: $(head -n 1 "$tmp/check")"
		else
			bad "the client's log against its stand-in"
			cat "$tmp/check"
		fi
	else
		bad "http_host run against its stand-in"
	fi
	kill "$sp" 2>/dev/null
	reap "$sp" 5 >/dev/null 2>&1
	echo "dry run: the board run makes web/ a project with wifi/ssid and wifi/psk from GYR_WIFI_SSID and"
	echo "         GYR_WIFI_PSK, runs gyr flash --monitor on $port until 'up A.B.C.D', then"
	echo "         http_host run A.B.C.D web/index.html -n $conns -T $secs into $log, and check_http.sh"
	exit $fail
fi

[ $fail = 0 ] || exit 2
[ -n "${GYR_WIFI_SSID:-}" ] && [ -n "${GYR_WIFI_PSK:-}" ] || {
	echo "http.sh: set GYR_WIFI_SSID and GYR_WIFI_PSK to the network the board joins" >&2
	exit 2
}
# The C3 is flashed with its second-stage bootloader and partition table,
# so from a project (docs/esp.md §12), made in the temporary directory as
# ble.sh makes its: web.gyr as src/main.gyr, the page and wifi/ beside
# gyr.toml (comptime reads are relative to the project directory,
# docs/comptime.md §4), gyr.toml web/'s with the paths made relative to
# there (a blob is named relative to its project), the bootloader
# declared, and [flash] and [esp] as test/hw/esp32c3/gyr_blink's. The
# network's name and passphrase are only ever in the temporary directory.
copy=$tmp/web
mkdir -p "$copy/src" "$copy/wifi" || exit 2
sed "s/sht40/$sensor/g; s/i2c\.i2c(GPIO5, GPIO6)/i2c.i2c(${pins%,*}, ${pins#*,})/" "$web/web.gyr" >"$copy/src/main.gyr" || exit 2
cp "$web/index.html" "$copy/index.html" || exit 2
printf '%s' "$GYR_WIFI_SSID" >"$copy/wifi/ssid"
printf '%s' "$GYR_WIFI_PSK" >"$copy/wifi/psk"
up=$(cd "$copy" && pwd -P | sed 's#[^/][^/]*#..#g; s#^/##')
awk -v r="$up$root/" -v boot="$up$root/vendor/esp32c3/bootloader.bin" '
	{ gsub(/"\.\.\/\.\.\/\.\.\/\.\.\//, "\"" r); print }
	/^\[c\]$/ { print "blobs = [\"" boot "\"]" }
	END { print ""; print "[flash]"; print "programmer = \"esp\""; print ""; print "[esp]"
	      print "flash_mode = \"dio\""; print "flash_freq = \"80m\""; print "flash_size = \"4MB\"" }
' "$web/gyr.toml" >"$copy/gyr.toml" || exit 2
(cd "$tmp" && exec "$gyr" flash --std "$root/std" "$copy" --port "$port" --monitor) >"$tmp/console" 2>&1 &
mp=$!
n=0
addr=
while [ -z "$addr" ] && [ $n -lt 1200 ] && kill -0 "$mp" 2>/dev/null; do
	sleep 0.1
	n=$((n + 1))
	addr=$(sed -n 's/.* info  *up \([0-9.]*\)$/\1/p' "$tmp/console" | head -n 1)
done
if [ -z "$addr" ]; then
	echo "http.sh: the board said no address in 120 s (the flash's ~500 KB, the PMK, the join, DHCP); its console:" >&2
	tail -n 20 "$tmp/console" >&2
	kill "$mp" 2>/dev/null
	reap "$mp" 5 >/dev/null 2>&1
	exit 2
fi
echo "the board is up at $addr; $conns connections for $secs s"
{
	echo "# board log: test/hw/esp32c3/http_host run against test/hw/esp32c3/web/web.gyr on an ESP32-C3 at $addr"
	echo "# $(date -u '+%Y-%m-%d %H:%M:%S UTC'), $("$gyr" --version 2>/dev/null | head -n 1), $conns connections, $secs s, a request per connection a second"
	bounded $((secs + 120)) "$host" run "$addr" "$web/index.html" -n "$conns" -T "$secs"
} >"$log"
kill "$mp" 2>/dev/null
reap "$mp" 5 >/dev/null 2>&1
sh "$root/test/hw/check_http.sh" -n "$conns" -m $((secs - 10)) "$log"
