#!/bin/sh
# mote run --watch (docs/host.md §10.2): a program copied into a temporary
# directory is run with --watch in the background; once it has printed
# its line, the copy is edited to print another, and --watch must build
# and run it again, saying which file changed; then it is stopped with
# SIGTERM. On each AArch64 host that runs here: natively, or
# linux-aarch64 in MOTE_CONTAINER (docs/host.md §10); a host that runs
# neither way is skipped with a line. Every wait is bounded
# (test/timeout.sh), so a --watch that never runs again fails the test.
#
# usage: sh test/host/watch.sh MOTE ROOT
set -u

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-watch.XXXXXX")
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
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${MOTE_CONTAINER:-}" ]; }; then
		echo "watch: $h skipped: not this machine${MOTE_CONTAINER:+ (MOTE_CONTAINER runs Linux images only)}"
		continue
	fi
	d=$tmp/$h
	mkdir -p "$d"
	printf '%s\n' 'use os.stdio' '' 'fn main() {' '    stdio.out("the first build\n")' '}' >"$d/w.mt"
	(cd "$d" && exec "$mote" run --host "$h" --watch w.mt) >"$d/out" 2>"$d/err" </dev/null &
	pid=$!
	ok=1
	until_seen "$d/err" 'watching 1 file for a change' 1 60 || ok=0
	if [ "$ok" = 1 ]; then
		sleep 1   # a file system with coarse modification times
		sed 's/the first build/the second build/' "$d/w.mt" >"$d/w.new"
		cat "$d/w.new" >"$d/w.mt"
		until_seen "$d/out" 'the second build' 1 60 || ok=0
		until_seen "$d/err" 'exit 0; watching 1 file for a change' 2 60 || ok=0
	fi
	kill -TERM "$pid" 2>/dev/null
	reap "$pid" 20 >/dev/null 2>&1
	ran=$((ran + 1))
	printf '%s\n' 'the first build' 'the second build' >"$d/want"
	if [ "$ok" != 1 ] || ! cmp -s "$d/want" "$d/out" || ! grep -q '^mote: run: w.mt changed: building again$' "$d/err" ||
		[ "$(grep -c 'watching 1 file for a change' "$d/err")" -ne 2 ]; then
		echo "FAIL watch: $h: mote run --watch did not build and run the edited program again"
		sed 's/^/  out: /' "$d/out"
		sed 's/^/  err: /' "$d/err"
		fail=$((fail + 1))
	fi
done
echo "watch: $ran hosts, $fail failed"
[ "$fail" -eq 0 ]
