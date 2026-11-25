#!/bin/sh
# std.os and the host's executor, run (docs/os.md §8, docs/exec.md §16):
# the programs of this directory built and run with `mote run` on each
# AArch64 host that runs here, their stdout, stderr and exit status (in
# the golden runner's format) against CASE.HOST.expected, and proj/'s
# tests through plain `mote test` (its mote.toml names macos-aarch64)
# against proj.expected. macos-aarch64 runs natively on an Apple silicon
# Mac; linux-aarch64 natively on Linux on AArch64, else in the container
# MOTE_CONTAINER names (docs/host.md §10). A host that can run neither way
# is skipped with a line. On Linux, std.os's files, sockets and processes
# are task 74's (docs/os.md §7): there only the programs that use the
# executor, the clocks, the arguments and stdio run. The cases are golden
# `mote check` cases as well. idle.mt's measurement is logged.
#
# usage: sh test/os/run.sh MOTE ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/os
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-os.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
esac

fail=0
ran=0

# golden NAME DIR CMD...: CMD run in DIR, against $here/NAME
golden() {
	name=$1
	dir=$2
	shift 2
	(cd "$dir" && bounded 120 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$here/$name" ] || ! cmp -s "$here/$name" "$tmp/actual"; then
			cp "$tmp/actual" "$here/$name"
			echo "UPDATED test/os/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/os/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

for h in macos-aarch64 linux-aarch64; do
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${MOTE_CONTAINER:-}" ]; }; then
		echo "os: $h skipped: not this machine${MOTE_CONTAINER:+ (MOTE_CONTAINER runs Linux images only)}"
		continue
	fi
	cases="idle ticks sleep"
	[ "$h" = macos-aarch64 ] && cases="$cases echo files"
	for c in $cases; do
		golden "$c.$h.expected" "$here" "$mote" run --host "$h" --until 20s "$c.mt"
	done
	MOTE_OS_ARG="set by run.sh" golden "args.$h.expected" "$here" "$mote" run --host "$h" args.mt \
		-- one "two words"
	# the measurement, for the log
	(cd "$here" && bounded 120 "$mote" run --host "$h" --until 20s idle.mt -- -v) </dev/null 2>&1 |
		sed -n "s/^slept/os: $h: idle.mt slept/p"
	if [ "$h" = macos-aarch64 ]; then
		golden proj.expected "$here/proj" "$mote" test --until 20s
	fi
done
echo "os: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
