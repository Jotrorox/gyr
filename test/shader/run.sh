#!/bin/sh
# The CPU-lanes engine's Done lines (docs/shader.md §12, Phase 4 task 90),
# against goldens in test/shader/expected/:
#
# - the particle step under `mote test` with no GPU, bit for bit against
#   its scalar reference, and the lowering of each part of Lane Mote
#   (test/shader/lanes/tests): on each host that runs here, macos-aarch64
#   and linux-aarch64 natively, linux-aarch64 in MOTE_CONTAINER and
#   linux-x86_64 natively or in MOTE_CONTAINER_AMD64 (a host that can run
#   neither way is skipped with a line);
# - the particle step over q<8,8> lanes on the RP2350, in the simulator
#   (test/shader/rp2350/tests).
#
# usage: sh test/shader/run.sh MOTE ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/shader
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-shader.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0

# golden NAME DIR CMD...: CMD run in DIR, against $here/expected/NAME
golden() {
	name=$1
	dir=$2
	shift 2
	(cd "$dir" && bounded 900 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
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
		if [ ! -f "$here/expected/$name" ] || ! cmp -s "$here/expected/$name" "$tmp/actual"; then
			cp "$tmp/actual" "$here/expected/$name"
			echo "UPDATED test/shader/expected/$name"
		fi
	elif ! diff -u "$here/expected/$name" "$tmp/actual" >"$tmp/diff"; then
		echo "FAIL test/shader/expected/$name differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

mkdir -p "$here/expected"
for host in macos-aarch64 linux-aarch64 linux-x86_64; do
	var=MOTE_CONTAINER
	[ "$host" = linux-x86_64 ] && var=MOTE_CONTAINER_AMD64
	eval "cont=\${$var:-}"
	if [ "$host" != "$native" ] && { [ "$host" = macos-aarch64 ] || [ -z "$cont" ]; }; then
		echo "skip  shader lanes on $host: neither this machine nor $var"
		continue
	fi
	golden "lanes.$host.txt" "$here/lanes" "$mote" test --host "$host" --until 300s tests
done
golden "rp2350.txt" "$here/rp2350" "$mote" test --target rp2350 tests

echo "shader: $ran runs, $fail failed"
[ "$fail" = 0 ]
