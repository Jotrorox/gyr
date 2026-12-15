#!/bin/sh
# The root checks and guard pages without a simulator (docs/host.md §13.4,
# Phase 4 task 72), against goldens: each case of this directory built with
# --no-root-check (root inference keeps what it found and reports none of
# its rules' errors) and --check-roots, and run, `gyr run --host HOST
# --check-roots --no-root-check CASE`; its stdout, stderr and exit code (in
# the golden runner's format) against CASE.HOST.expected:
#
#   kept.gyr   a reference kept across a pop: the root check's trap names the
#             store, its root (the elements of xs below the length) and the
#             data stack it lands in;
#   freed.gyr  a reference that outlives its growing array: the store lands
#             above the data stack's top, freed;
#   deep.gyr   a recursion with no end: main's stack runs into its guard;
#   lying.gyr  a C call (libSystem's realpath) with a lying #[stack_bound]:
#             main's stack, sized from that bound, runs into its guard;
#   overrun.gyr  a C call (memset) that writes past a growing array: its data
#             stack's guard page (lying.gyr and overrun.gyr on macos-aarch64
#             only: a Linux image has no C).
#
# A host runs natively when it is this machine, linux-aarch64 else in the
# container GYR_CONTAINER names (docs/host.md §10); a host that can run
# neither way is skipped with a line. The cases are golden `gyr check`
# cases as well, refused by root inference where they should be.
#
# usage: sh test/host/roots/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/host/roots
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-roots.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
esac

fail=0
ran=0

# golden NAME CMD...: CMD run in $here, against $here/NAME
golden() {
	name=$1
	shift
	(cd "$here" && bounded 120 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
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
			echo "UPDATED test/host/roots/$name"
		fi
	elif ! diff -u "$here/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/host/roots/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

for h in macos-aarch64 linux-aarch64; do
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${GYR_CONTAINER:-}" ]; }; then
		echo "host roots: $h skipped: not this machine${GYR_CONTAINER:+ (GYR_CONTAINER runs Linux images only)}"
		continue
	fi
	for c in kept freed deep lying overrun; do
		case $c in lying | overrun) [ "$h" = macos-aarch64 ] || continue ;; esac
		golden "$c.$h.expected" "$gyr" run --host "$h" --check-roots --no-root-check "$c.gyr"
	done
done
echo "host roots: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
