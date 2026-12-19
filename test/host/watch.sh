#!/bin/sh
# gyr run --watch (docs/host.md §10.2): a program copied into a temporary
# directory is run with --watch in the background; once it has printed
# its line, the copy is edited to print another, and --watch must build
# and run it again, saying which file changed; then it is stopped with
# SIGTERM. On each AArch64 host that runs here: natively, or
# linux-aarch64 in GYR_CONTAINER (docs/host.md §10); a host that runs
# neither way is skipped with a line. Every wait is bounded
# (test/timeout.sh), so a --watch that never runs again fails the test.
#
# usage: sh test/host/watch.sh GYR ROOT
set -u

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-watch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
esac

fail=0
ran=0

# until_seen FILE TEXT COUNT SECS: waits until FILE holds COUNT lines with
# TEXT, at most SECS seconds
until_seen() {
	_n=0
	while [ "$(grep -c "$2" "$1" 2>/dev/null)" -lt "$3" ]; do
		[ "$_n" -ge $(($4 * 10)) ] && return 1
		sleep 0.1
		_n=$((_n + 1))
	done
	return 0
}

for h in macos-aarch64 linux-aarch64; do
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${GYR_CONTAINER:-}" ]; }; then
		echo "watch: $h skipped: not this machine${GYR_CONTAINER:+ (GYR_CONTAINER runs Linux images only)}"
		continue
	fi
	d=$tmp/$h
	mkdir -p "$d"
	printf '%s\n' 'use os.stdio' '' 'fn main() {' '    stdio.out("the first build\n")' '}' >"$d/w.gyr"
	(cd "$d" && exec "$gyr" run --host "$h" --watch w.gyr) >"$d/out" 2>"$d/err" </dev/null &
	pid=$!
	ok=1
	until_seen "$d/err" 'watching 1 file for a change' 1 60 || ok=0
	if [ "$ok" = 1 ]; then
		sleep 1   # a file system with coarse modification times
		sed 's/the first build/the second build/' "$d/w.gyr" >"$d/w.new"
		cat "$d/w.new" >"$d/w.gyr"
		until_seen "$d/out" 'the second build' 1 60 || ok=0
		until_seen "$d/err" 'exit 0; watching 1 file for a change' 2 60 || ok=0
	fi
	kill -TERM "$pid" 2>/dev/null
	reap "$pid" 20 >/dev/null 2>&1
	ran=$((ran + 1))
	printf '%s\n' 'the first build' 'the second build' >"$d/want"
	if [ "$ok" != 1 ] || ! cmp -s "$d/want" "$d/out" || ! grep -q '^gyr: run: w.gyr changed: building again$' "$d/err" ||
		[ "$(grep -c 'watching 1 file for a change' "$d/err")" -ne 2 ]; then
		echo "FAIL watch: $h: gyr run --watch did not build and run the edited program again"
		sed 's/^/  out: /' "$d/out"
		sed 's/^/  err: /' "$d/err"
		fail=$((fail + 1))
	fi
done

# An editor run ends with its program, and the Stop action terminates
# both the compiler and the process it started.
if [ -n "$native" ]; then
	d=$tmp/managed
	mkdir -p "$d"
	printf '%s\n' 'use fmt' 'use os.sys' 'use os.clock' '' 'fn main() {' \
		'    fmt.println("job {}", sys.getpid())' '    clock.sleep(15.s())' '}' >"$d/main.gyr"
	GYR_RUN_MANAGED=1 "$gyr" run --host native "$d/main.gyr" >"$d/out" 2>"$d/err" </dev/null &
	pid=$!
	until_seen "$d/out" '^job [0-9][0-9]*$' 1 10
	child=$(awk '/^job [0-9]+$/ { print $2 }' "$d/out")
	kill -TERM "$pid" 2>/dev/null
	reap "$pid" 5 >/dev/null 2>&1
	rc=$?
	if [ "$rc" -ne 143 ] || [ -z "$child" ] || kill -0 "$child" 2>/dev/null; then
		echo "FAIL watch: managed run did not stop with its child"
		sed 's/^/  err: /' "$d/err"
		fail=$((fail + 1))
	fi
fi
echo "watch: $ran hosts, $fail failed"
[ "$fail" -eq 0 ]
