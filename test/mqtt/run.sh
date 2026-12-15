#!/bin/sh
# lib/mqtt end-to-end integration tests:
#   1. Type-check examples/mqtt_server and examples/mqtt_client on every host.
#   2. Build both CLI binaries into a temporary directory and exercise live TCP
#      MQTT 3.1, 3.1.1, and 5.0 sessions over loopback (ephemeral port 0):
#      - PINGREQ/PINGRESP across 3.1, 3.1.1, and 5.0
#      - Cross-version pub/sub (3.1.1 -> 5.0, QoS 0/1/2, MQTT 5.0 properties)
#      - Retained messages (5.0 publisher -> 3.1.1 subscriber)
#      - Username/password authentication (refuse anon/wrong, accept valid)
#      - Interactive server CLI (stats, retained, pub, quit) & client shell
#
# usage: sh test/mqtt/run.sh GYR ROOT
set -u
gyr=${1:?usage: run.sh GYR ROOT}
root=${2:?usage: run.sh GYR ROOT}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-mqtt.XXXXXX") || exit 2
srv_pid=
auth_pid=
sub_pid=
cleanup() {
	[ -n "$srv_pid" ] && kill "$srv_pid" 2>/dev/null
	[ -n "$auth_pid" ] && kill "$auth_pid" 2>/dev/null
	[ -n "$sub_pid" ] && kill "$sub_pid" 2>/dev/null
	rm -rf "$tmp"
}
trap cleanup EXIT

fail=0
ran=0
bad() {
	echo "FAIL  mqtt: $*" >&2
	fail=$((fail + 1))
}

# ---- 1. Type-check both examples on every machine ----------------------------

for ex in mqtt_server mqtt_client; do
	ran=$((ran + 1))
	if (cd "$root/examples/$ex" && "$gyr" check) >"$tmp/$ex.check" 2>&1; then
		echo "ok    mqtt $ex: examples/$ex checks"
	else
		sed 's/^/  /' "$tmp/$ex.check"
		bad "examples/$ex does not check"
	fi
done

# Only run native binaries on hosts gyr compiles natively for
native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64" | "Linux arm64") native=linux-aarch64 ;;
"Linux x86_64" | "Linux amd64") native=linux-x86_64 ;;
esac
if [ -z "$native" ]; then
	echo "skip  mqtt live: $(uname -s) $(uname -m) is not a native host here"
	echo "mqtt: $ran runs, $fail failed"
	[ "$fail" = 0 ]
	exit
fi

# ---- 2. Build both CLI binaries into $tmp ------------------------------------

ran=$((ran + 1))
if ! bounded 120 "$gyr" build --host "$native" "$root/examples/mqtt_server" -o "$tmp/mqtt_server" >"$tmp/srv.build" 2>&1; then
	cat "$tmp/srv.build"
	bad "examples/mqtt_server build failed"
	echo "mqtt: $ran runs, $fail failed"
	exit 1
fi
if ! bounded 120 "$gyr" build --host "$native" "$root/examples/mqtt_client" -o "$tmp/mqtt_client" >"$tmp/cli.build" 2>&1; then
	cat "$tmp/cli.build"
	bad "examples/mqtt_client build failed"
	echo "mqtt: $ran runs, $fail failed"
	exit 1
fi
echo "ok    mqtt build: mqtt_server and mqtt_client built for $native"

# Helper: wait up to 5s for mqtt_server to print its bound port
wait_port() {
	_log=$1
	_w=0
	while [ "$_w" -lt 50 ]; do
		_line=$(grep '^mqtt_server listening on ' "$_log" 2>/dev/null | head -n 1)
		if [ -n "$_line" ]; then
			printf '%s\n' "$_line" | sed -n 's/.*:\([0-9][0-9]*\) .*/\1/p'
			return 0
		fi
		sleep 0.1
		_w=$((_w + 1))
	done
	return 1
}

# ---- 3. Live broker: ping (3.1, 3.1.1, 5.0), pub/sub QoS 0/1/2, retained -----

mkfifo "$tmp/srv.in"
"$tmp/mqtt_server" --bind 127.0.0.1 --port 0 --verbose <"$tmp/srv.in" >"$tmp/srv.out" 2>"$tmp/srv.err" &
srv_pid=$!
# Keep the FIFO open for writing so stdin_console stays active for commands
exec 7>"$tmp/srv.in"

port=$(wait_port "$tmp/srv.out")
if [ -z "$port" ]; then
	cat "$tmp/srv.out" "$tmp/srv.err"
	bad "mqtt_server did not report listening port"
	exit 1
fi

# 3a. Ping across MQTT 3.1, 3.1.1, and 5.0
for ver in 3.1 3.1.1 5.0; do
	ran=$((ran + 1))
	if bounded 10 "$tmp/mqtt_client" ping -p "$port" -V "$ver" >"$tmp/ping-$ver.out" 2>&1 &&
		grep -q "^pong from 127.0.0.1:$port" "$tmp/ping-$ver.out"; then
		echo "ok    mqtt ping ($ver): $(cat "$tmp/ping-$ver.out")"
	else
		cat "$tmp/ping-$ver.out"
		bad "ping ($ver) failed"
	fi
done

# 3b. Cross-version pub/sub (QoS 0, 1, 2 + MQTT 5.0 properties)
ran=$((ran + 1))
"$tmp/mqtt_client" sub -p "$port" -V 5.0 -t "sensors/#" -q 2 -C 3 --timeout 10 -v >"$tmp/sub.out" 2>"$tmp/sub.err" &
sub_pid=$!
# Wait briefly for subscriber to register
_sw=0
while [ "$_sw" -lt 30 ] && ! grep -q "subscribed 'sensors/#'" "$tmp/sub.out" 2>/dev/null; do
	sleep 0.1
	_sw=$((_sw + 1))
done

bounded 10 "$tmp/mqtt_client" pub -p "$port" -V 3.1.1 -t "sensors/a" -m "from-v311-q0" -q 0 || bad "pub v3.1.1 qos 0 failed"
bounded 10 "$tmp/mqtt_client" pub -p "$port" -V 5.0 -t "sensors/b" -m "from-v5-q1" -q 1 --content-type "text/plain" --prop "env=test" || bad "pub v5 qos 1 failed"
bounded 10 "$tmp/mqtt_client" pub -p "$port" -V 5.0 -t "sensors/c" -m "from-v5-q2" -q 2 --response-topic "reply/c" --correlation "cid-42" || bad "pub v5 qos 2 failed"

reap "$sub_pid" 10
sub_rc=$?
sub_pid=
if [ "$sub_rc" = 0 ] &&
	grep -q "sensors/a: from-v311-q0" "$tmp/sub.out" &&
	grep -q "sensors/b: from-v5-q1" "$tmp/sub.out" &&
	grep -q "content-type: text/plain" "$tmp/sub.out" &&
	grep -q "prop env=test" "$tmp/sub.out" &&
	grep -q "sensors/c: from-v5-q2" "$tmp/sub.out" &&
	grep -q "response-topic: reply/c" "$tmp/sub.out" &&
	grep -q "correlation-data: cid-42" "$tmp/sub.out"; then
	echo "ok    mqtt pub/sub: cross-version 3.1.1 & 5.0 QoS 0/1/2 + properties"
else
	cat "$tmp/sub.out" "$tmp/sub.err"
	bad "pub/sub output mismatch (rc=$sub_rc)"
fi

# 3c. Retained message: v5 publisher -> v3.1.1 subscriber
ran=$((ran + 1))
bounded 10 "$tmp/mqtt_client" pub -p "$port" -V 5.0 -t "config/theme" -m "dark" -q 1 -r || bad "retained pub failed"
if bounded 10 "$tmp/mqtt_client" sub -p "$port" -V 3.1.1 -t "config/theme" -q 1 -C 1 --timeout 5 >"$tmp/ret.out" 2>"$tmp/ret.err" &&
	grep -q "^config/theme: dark\$" "$tmp/ret.out"; then
	echo "ok    mqtt retained: v5 retained delivered to v3.1.1 subscriber"
else
	cat "$tmp/ret.out" "$tmp/ret.err"
	bad "retained message test failed"
fi

# 3d. Interactive client shell + interactive server CLI (stats, retained, pub, quit)
ran=$((ran + 1))
printf 'sub sys/# 1\npub1 sys/echo hello-shell\nping\ninfo\nquit\n' |
	bounded 10 "$tmp/mqtt_client" shell -p "$port" -V 5.0 -i "shell-cli" >"$tmp/shell.out" 2>"$tmp/shell.err"
sh_rc=$?
if [ "$sh_rc" = 0 ] &&
	grep -q "subscribed 'sys/#'" "$tmp/shell.out" &&
	grep -q "client_id=shell-cli" "$tmp/shell.out"; then
	echo "ok    mqtt client shell: interactive sub/pub/ping/info/quit"
else
	cat "$tmp/shell.out" "$tmp/shell.err"
	bad "mqtt_client shell failed (rc=$sh_rc)"
fi

ran=$((ran + 1))
printf 'stats\nretained\npub sys/from-broker hi\nquit\n' >&7
exec 7>&-
reap "$srv_pid" 10
srv_rc=$?
srv_pid=
if [ "$srv_rc" = 0 ] &&
	grep -q "^stats: " "$tmp/srv.out" &&
	grep -q "topic=config/theme" "$tmp/srv.out" &&
	grep -q "^mqtt_server stopped\$" "$tmp/srv.out"; then
	echo "ok    mqtt server cli: stats, retained, pub, and graceful quit"
else
	cat "$tmp/srv.out" "$tmp/srv.err"
	bad "mqtt_server interactive CLI failed (rc=$srv_rc)"
fi

# ---- 4. Authentication test --------------------------------------------------

ran=$((ran + 1))
"$tmp/mqtt_server" --bind 127.0.0.1 --port 0 --no-stdin --auth alice:secret >"$tmp/auth.out" 2>"$tmp/auth.err" &
auth_pid=$!
auth_port=$(wait_port "$tmp/auth.out")
if [ -z "$auth_port" ]; then
	cat "$tmp/auth.out" "$tmp/auth.err"
	bad "auth mqtt_server did not start"
else
	auth_ok=1
	if bounded 5 "$tmp/mqtt_client" ping -p "$auth_port" >"$tmp/a1.out" 2>&1; then
		bad "anonymous client should have been rejected"
		auth_ok=0
	fi
	if bounded 5 "$tmp/mqtt_client" ping -p "$auth_port" -u alice -P wrong >"$tmp/a2.out" 2>&1; then
		bad "wrong password should have been rejected"
		auth_ok=0
	fi
	if ! bounded 5 "$tmp/mqtt_client" ping -p "$auth_port" -u alice -P secret >"$tmp/a3.out" 2>&1; then
		cat "$tmp/a3.out"
		bad "valid credentials were rejected"
		auth_ok=0
	fi
	if [ "$auth_ok" = 1 ]; then
		echo "ok    mqtt auth: anonymous and bad password rejected, valid credentials accepted"
	fi
fi
kill "$auth_pid" 2>/dev/null
reap "$auth_pid" 5 >/dev/null 2>&1
auth_pid=

echo "mqtt: $ran runs, $fail failed"
[ "$fail" = 0 ]
