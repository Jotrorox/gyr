#!/bin/sh
# The root checks and guard pages without a simulator (docs/host.md §13.4,
# Phase 4 task 72), against goldens: each case of this directory built with
# --no-root-check (root inference keeps what it found and reports none of
# its rules' errors) and --check-roots, and run, `mote run --host HOST
# --check-roots --no-root-check CASE`; its stdout, stderr and exit code (in
# the golden runner's format) against CASE.HOST.expected:
#
#   kept.mt   a reference kept across a pop: the root check's trap names the
#             store, its root (the elements of xs below the length) and the
#             data stack it lands in;
#   freed.mt  a reference that outlives its growing array: the store lands
#             above the data stack's top, freed;
#   deep.mt   a recursion with no end: main's stack runs into its guard;
#   lying.mt  a C call (libSystem's realpath) with a lying #[stack_bound]:
#             main's stack, sized from that bound, runs into its guard;
#   overrun.mt  a C call (memset) that writes past a growing array: its data
#             stack's guard page (lying.mt and overrun.mt on macos-aarch64
#             only: a Linux image has no C).
#
# A host runs natively when it is this machine, linux-aarch64 else in the
# container MOTE_CONTAINER names (docs/host.md §10); a host that can run
# neither way is skipped with a line. The cases are golden `mote check`
# cases as well, refused by root inference where they should be.
#
# usage: sh test/host/roots/run.sh MOTE ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/host/roots
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-roots.XXXXXX")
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
	if [ "$h" != "$native" ] && { [ "$h" = macos-aarch64 ] || [ -z "${MOTE_CONTAINER:-}" ]; }; then
		echo "host roots: $h skipped: not this machine${MOTE_CONTAINER:+ (MOTE_CONTAINER runs Linux images only)}"
		continue
	fi
	for c in kept freed deep lying overrun; do
		case $c in lying | overrun) [ "$h" = macos-aarch64 ] || continue ;; esac
		golden "$c.$h.expected" "$mote" run --host "$h" --check-roots --no-root-check "$c.mt"
	done
done
echo "host roots: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
