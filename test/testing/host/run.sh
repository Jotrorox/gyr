#!/bin/sh
# mote test on the AArch64 hosts (docs/tools.md §2.8), against goldens: the
# cases of this directory run as `mote test --host HOST --until 2s CASE`
# from here, their stdout, stderr and exit code (in the golden runner's
# format) against CASE.HOST.expected; and proj/, speed/ and vec/
# (opt = "speed", docs/host.md §8.5; vec/: the stage vectorize,
# docs/simd.md §12), whose mote.toml names macos-aarch64, as plain `mote
# test` against proj.expected, speed.expected and vec.expected. A host
# runs natively when it is this machine, linux-aarch64 else in the container
# MOTE_CONTAINER names (docs/host.md §10: e.g. "podman run --rm --init
# --pull=never -v {dir}:/w:ro docker.io/library/busybox /w/{name}"); a
# host that can run neither way is skipped with a line. Golden cases
# cannot skip by platform, so this is a script step; the cases are golden
# `mote check` cases as well.
#
# usage: sh test/testing/host/run.sh MOTE ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/testing/host
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-hosttest.XXXXXX")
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
	(cd "$dir" && bounded 600 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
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
			echo "UPDATED test/testing/host/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/testing/host/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

for h in macos-aarch64 linux-aarch64; do
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${MOTE_CONTAINER:-}" ]; }; then
		echo "host test: $h skipped: not this machine${MOTE_CONTAINER:+ (MOTE_CONTAINER runs Linux images only)}"
		continue
	fi
	for c in "$here"/*.mt; do
		b=${c##*/}
		golden "${b%.mt}.$h.expected" "$here" "$mote" test --host "$h" --until 2s "$b"
	done
	if [ "$h" = macos-aarch64 ]; then
		golden proj.expected "$here/proj" "$mote" test
		golden speed.expected "$here/speed" "$mote" test
		golden vec.expected "$here/vec" "$mote" test
	fi
done
# Windows (docs/windows.md §6): through the runner MOTE_WINDOWS names, the
# cases and the three projects with --host windows-x86_64
if [ -n "${MOTE_WINDOWS:-}" ]; then
	h=windows-x86_64
	for c in "$here"/*.mt; do
		b=${c##*/}
		golden "${b%.mt}.$h.expected" "$here" "$mote" test --host "$h" --until 2s "$b"
	done
	for p in proj speed vec; do
		golden "$p.$h.expected" "$here/$p" "$mote" test --host "$h"
	done
else
	echo "host test: windows-x86_64 skipped: MOTE_WINDOWS names no Windows machine (docs/windows.md §6)"
fi
echo "host test: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
