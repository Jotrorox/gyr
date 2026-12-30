#!/bin/sh
# A single long-lived session. Wait for a completed iteration before
# saving again, and bound both startup and shutdown on every failure.
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-test-watch.XXXXXX")
pid=
cleanup() {
	if [ -n "$pid" ]; then
		kill -TERM "$pid" 2>/dev/null || :
		reap "$pid" 10 || :
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
fail() {
	echo "test --watch: $*" >&2
	cat "$tmp/log" >&2
	exit 1
}
iteration=0
finished() {
	iteration=$((iteration + 1))
	n=0
	while [ "$(grep -c 'watching for changes' "$tmp/log" || :)" -lt "$iteration" ]; do
		kill -0 "$pid" 2>/dev/null || fail "stopped early"
		[ "$n" -lt 200 ] || fail "timed out on iteration $iteration"
		sleep 0.1
		n=$((n + 1))
	done
	awk -v i="$iteration" 'n == i-1 {print} /watching for changes/ {n++}' "$tmp/log" >"$tmp/run"
	grep -q "exit $1, watching" "$tmp/run" || fail "expected status $1"
	got=$(awk '/^(ok|FAIL) / {print $2}' "$tmp/run" | paste -sd ' ' -)
	[ "$got" = "$2" ] || fail "expected '$2', got '$got'"
}
app=$tmp/app
mkdir -p "$app/src/helper" "$app/tests"
printf '[project]\nname = "watch"\n[target]\ndevice = "attiny85"\n' >"$app/gyr.toml"
printf 'a' >"$app/data"
helper() {
	printf 'pub fn value() -> u8 { %s }\n' "$1" >"$tmp/save"
	mv "$tmp/save" "$app/src/helper/value.gyr"
}
helper 1
cat >"$app/tests/a.gyr" <<'EOF'
use helper
const DATA = comptime io.read_bytes("data")
#[test]
fn one() { assert(helper.value() != 0) }
#[test]
fn two() { assert(DATA.len() != 0) }
EOF
: >"$tmp/log"
GYR_CACHE=$tmp/cache "$gyr" test --watch "$app" >"$tmp/log" 2>&1 </dev/null &
pid=$!
finished 0 'one two'
helper 2
finished 0 one
grep -q '1 of 2 tests.*unchanged' "$tmp/run" || fail 'missing skip count'
helper 0
finished 1 one
helper true
finished 1 ''
grep -q 'expected u8, found bool' "$tmp/run" || fail 'missing diagnostic'
helper 3
finished 0 'one two'
printf 'b' >"$app/data"
finished 0 'one two'
rm "$app/data"
finished 1 ''
grep -q "cannot read 'data'" "$tmp/run" || fail 'missing file diagnostic'
printf 'c' >"$app/data"
finished 0 'one two'
printf 'pub const STEP: u8 = 3\npub fn value() -> u8 { STEP }\n' >"$app/src/helper/value.gyr"
finished 0 'one two'
printf 'pub const STEP: u8 = 4\npub fn value() -> u8 { STEP }\n' >"$app/src/helper/value.gyr"
finished 0 one
printf '#[test]\nfn three() { assert(true) }\n' >"$app/tests/b.gyr"
finished 0 'one two three'
rm "$app/tests/b.gyr"
finished 0 'one two'
mkdir -p "$app/new/tests"
printf '#[test]\nfn added() { assert(true) }\n' >"$app/new/tests/a.gyr"
finished 0 added
kill -TERM "$pid"
status=0
reap "$pid" 10 || status=$?
pid=
[ "$status" = 143 ] || fail "exit on SIGTERM was $status"
echo "test --watch: $iteration runs, affected selection, discovery and recovery"
