#!/bin/sh
# gyr test on the AArch64 hosts (docs/tools.md §2.8), against goldens: the
# cases of this directory run as `gyr test --host HOST --until 2s CASE`
# from here, their stdout, stderr and exit code (in the golden runner's
# format) against CASE.HOST.expected; and proj/, speed/ and vec/
# (opt = "speed", docs/host.md §8.5; vec/: the stage vectorize,
# docs/simd.md §12), whose gyr.toml names macos-aarch64, as plain `gyr
# test` against proj.expected, speed.expected and vec.expected. A host
# runs natively when it is this machine, linux-aarch64 else in the container
# GYR_CONTAINER names (docs/host.md §10: e.g. "podman run --rm --init
# --pull=never -v {dir}:/w:ro docker.io/library/busybox /w/{name}"); a
# host that can run neither way is skipped with a line. Golden cases
# cannot skip by platform, so this is a script step; the cases are golden
# `gyr check` cases as well.
#
# usage: sh test/testing/host/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/testing/host
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-hosttest.XXXXXX")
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
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${GYR_CONTAINER:-}" ]; }; then
		echo "host test: $h skipped: not this machine${GYR_CONTAINER:+ (GYR_CONTAINER runs Linux images only)}"
		continue
	fi
	for c in "$here"/*.gyr; do
		b=${c##*/}
		golden "${b%.gyr}.$h.expected" "$here" "$gyr" test --host "$h" --until 2s "$b"
	done
	if [ "$h" = macos-aarch64 ]; then
		golden proj.expected "$here/proj" "$gyr" test
		golden speed.expected "$here/speed" "$gyr" test
		golden vec.expected "$here/vec" "$gyr" test
	fi
done
# Windows (docs/windows.md §6): through the runner GYR_WINDOWS names, the
# cases and the three projects with --host windows-x86_64
if [ -n "${GYR_WINDOWS:-}" ]; then
	h=windows-x86_64
	for c in "$here"/*.gyr; do
		b=${c##*/}
		golden "${b%.gyr}.$h.expected" "$here" "$gyr" test --host "$h" --until 2s "$b"
	done
	for p in proj speed vec; do
		golden "$p.$h.expected" "$here/$p" "$gyr" test --host "$h"
	done
else
	echo "host test: windows-x86_64 skipped: GYR_WINDOWS names no Windows machine (docs/windows.md §6)"
fi
echo "host test: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
