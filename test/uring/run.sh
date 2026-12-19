#!/bin/sh
# Task 75's Done lines (docs/os.md §3.5): the echo server of test/uring/echo
# with N (10 000) connections from the Phase 3 test client
# (test/net/netclient.c's socket mode), at ≤ 32 KB of Gyr code (the text
# `gyr size --host` prints), ≤ 4 MB resident (the server's VmRSS from
# /proc/self/status; ru_maxrss on macOS) and 0 % CPU while it sits idle
# with every connection open (its utime + stime from /proc/self/stat over
# two seconds; getrusage on macOS), on each of three legs:
#
#   linux-aarch64 io_uring   the manifest's first wake kind
#   linux-aarch64 epoll      the same program built with --wake epoll
#   macos-aarch64 kqueue
#
# and on each leg test/uring/ops/ops.gyr's lines (files by awaits, the timer
# queue, a read cancelled in flight, 100 operations at once) against
# ops/ops.run.expected. linux-aarch64 runs natively on Linux on AArch64,
# else in the container GYR_CONTAINER names (GYR_CONTAINER_URING, when
# set, for the io_uring leg); macos-aarch64 on an Apple silicon Mac. A leg
# that cannot run here is skipped with a line saying why. Before the
# io_uring leg, test/uring/probe.gyr asks for a ring where the leg runs:
# when it cannot have one (Docker's and podman's default seccomp profiles
# block the io_uring_* calls; SELinux's container label too), the leg
# FAILS with that line, never falls back to epoll. The container's client
# is a static linux-aarch64 build of netclient.c ($LINUX_CC, else zig cc
# -target aarch64-linux-musl). Each leg's numbers are printed; UPDATE=1
# writes them into test/uring/results.txt (a skipped leg keeps its line).
#
# usage: sh test/uring/run.sh GYR ROOT
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/uring
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-uring.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

N=${N:-10000}
ROUNDS=${ROUNDS:-3}
CODE_MAX=32768
RSS_MAX_KB=4096

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
esac

fail=0
: >"$tmp/results"

flunk() {
	echo "FAIL uring: $*"
	fail=$((fail + 1))
}

# the client, for this machine
cflags="-std=c11 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wformat=2 -Wvla -O2"
# shellcheck disable=SC2086
if ! ${CC:-cc} $cflags -o "$tmp/netclient" "$root/test/net/netclient.c" >"$tmp/cc.out" 2>&1; then
	flunk "netclient.c does not build:"
	sed 's/^/      /' "$tmp/cc.out" | head -n 20
	exit 1
fi

# the code: what `gyr size --host` says the text is, and the wake source
size() {   # size NAME HOST [--wake W]
	sn=$1
	shift
	if ! "$gyr" size --host "$@" "$here/echo" >"$tmp/size.$sn" 2>&1; then
		echo 0
		return
	fi
	sed -n 's/^text \([0-9]*\),.*/\1/p' "$tmp/size.$sn"
}

# leg NAME HOST HOW [--wake W]: the echo server built, run with the client
# (HOW: native or container), its numbers gated, and ops.gyr's lines
leg() {
	name=$1
	h=$2
	how=$3
	shift 3
	code=$(size "$name" "$h" "$@")
	if [ "$code" = 0 ]; then
		flunk "$name: gyr size --host $h $* test/uring/echo:"
		sed 's/^/      /' "$tmp/size.$name" | head -n 20
	fi
	wake=$(sed -n 's/^wake source: //p' "$tmp/size.$name")
	d=$tmp/$name
	mkdir -p "$d"
	if ! "$gyr" build --host "$h" "$@" "$here/echo" -o "$d/echo" >"$d/build.out" 2>&1; then
		flunk "$name: the echo server does not build:"
		sed 's/^/      /' "$d/build.out" | head -n 20
		return
	fi
	cp "$here/leg.sh" "$d/leg.sh"
	if [ "$how" = native ]; then
		cp "$tmp/netclient" "$d/client"
		(ulimit -n $((N * 2 + 256)) 2>/dev/null; bounded 300 sh "$d/leg.sh" echo client "$N" "$ROUNDS") \
			</dev/null >"$d/out" 2>&1
	else
		cp "$tmp/netclient.linux" "$d/client"
		cmd=$(printf '%s\n' "$container" | sed "s|{dir}|$d|g; s|{name}|leg.sh|g; s|{image}|$d/leg.sh|g")
		bounded 300 sh -c "$cmd echo client $N $ROUNDS" </dev/null >"$d/out" 2>&1
	fi
	rc=$?
	sed 's/^/      /' "$d/out"
	report=$(sed -n 's/^server: echo: //p' "$d/out")
	if [ "$rc" -ne 0 ] || [ -z "$report" ] || ! grep -q '^client ok' "$d/out"; then
		flunk "$name: the echo with $N connections failed (status $rc)"
		return
	fi
	set -- $(printf '%s\n' "$report" | sed 's/[^0-9 ]//g')
	# peak, now, refused, bytes, cpu, rss, idle ms, idle us, percent
	peak=$1 refused=$3 rss=$6 idle_ms=$7 idle_us=$8 pct=$9
	echo "uring: $name ($wake): code $code bytes, $peak connections at once, resident $rss KB, $idle_us us of CPU in $idle_ms ms idle ($pct %)"
	[ "$code" -gt 0 ] && [ "$code" -le "$CODE_MAX" ] || flunk "$name: $code bytes of code, more than $CODE_MAX"
	[ "$peak" -eq "$N" ] && [ "$refused" -eq 0 ] || flunk "$name: $peak connections at once ($refused refused), not $N"
	[ "$rss" -le "$RSS_MAX_KB" ] || flunk "$name: resident $rss KB, more than $RSS_MAX_KB"
	[ "$pct" -eq 0 ] || flunk "$name: $pct % of CPU while idle, not 0"
	printf '%-24s %-9s %6s B %7s %6s KB %6s us (%s %%)\n' "$h" "${wake% (the fallback)}" "$code" "$peak" \
		"$rss" "$idle_us" "$pct" >>"$tmp/results"
}

# ops.gyr on one leg, against ops.run.expected
ops() {   # ops NAME HOST [--wake W]
	on=$1
	shift
	(cd "$here/ops" && bounded 120 "$gyr" run --host "$@" --until 20s ops.gyr) </dev/null >"$tmp/ops.$on" 2>&1
	echo "--- exit $?" >>"$tmp/ops.$on"
	if diff -u "$here/ops/ops.run.expected" "$tmp/ops.$on" >"$tmp/ops.diff"; then
		echo "uring: $on: ops.gyr's $(($(wc -l <"$tmp/ops.$on") - 1)) lines"
	else
		flunk "$on: ops.gyr's lines differ"
		sed '1,2d; s/^/      /' "$tmp/ops.diff"
	fi
}

# Even hosts without a Linux runner must lower the cancellation paths
# and build the registered writes for both Linux calling conventions.
for arch in linux-aarch64 linux-x86_64; do
	"$gyr" ir --host "$arch" --after async --verify "$here/batch.gyr" >/dev/null &&
		"$gyr" build --host "$arch" --check-roots "$here/batch.gyr" -o "$tmp/batch" >/dev/null ||
		flunk "$arch: registered batch cross-build failed"
done

batch() {
	(cd "$here" && bounded 120 "$gyr" run --host "$@" --check-roots --until 20s batch.gyr) </dev/null ||
		flunk "$*: registered batch test failed"
}

if [ "$(uname -s) $(uname -m)" = "Linux x86_64" ]; then
	batch linux-x86_64 --wake epoll
	if bounded 120 "$gyr" run --host linux-x86_64 "$here/probe.gyr" </dev/null; then
		batch linux-x86_64
	else
		echo "uring: linux-x86_64 batch skipped: io_uring unavailable"
	fi
fi

# macos-aarch64: kqueue
if [ "$native" = macos-aarch64 ]; then
	leg macos-kqueue macos-aarch64 native
	ops macos-kqueue macos-aarch64
else
	echo "uring: macos-aarch64 skipped: not this machine"
fi

# linux-aarch64: io_uring, then epoll
lhow=
if [ "$native" = linux-aarch64 ]; then
	lhow=native
	cp "$tmp/netclient" "$tmp/netclient.linux"
elif [ -n "${GYR_CONTAINER:-}" ]; then
	lcc=${LINUX_CC:-}
	if [ -z "$lcc" ] && command -v zig >/dev/null 2>&1; then
		lcc="zig cc -target aarch64-linux-musl"
	fi
	if [ -z "$lcc" ]; then
		echo "uring: linux-aarch64 skipped: no C compiler for a static linux-aarch64 client (LINUX_CC, or zig)"
	# shellcheck disable=SC2086
	elif ! $lcc -static $cflags -o "$tmp/netclient.linux" "$root/test/net/netclient.c" >"$tmp/lcc.out" 2>&1; then
		flunk "netclient.c does not build for linux-aarch64 ($lcc):"
		sed 's/^/      /' "$tmp/lcc.out" | head -n 20
	else
		lhow=container
	fi
else
	echo "uring: linux-aarch64 skipped: not this machine (GYR_CONTAINER runs Linux images)"
fi
if [ -n "$lhow" ]; then
	plain=${GYR_CONTAINER:-}
	# the ring first, where the leg runs: no ring is a failure, not epoll
	container=${GYR_CONTAINER_URING:-$plain}
	(cd "$here" && GYR_CONTAINER=$container bounded 120 "$gyr" run --host linux-aarch64 probe.gyr) \
		</dev/null >"$tmp/probe" 2>&1
	if [ $? -ne 0 ] || ! grep -q 'made a ring' "$tmp/probe"; then
		flunk "linux-aarch64: io_uring is not available where the io_uring leg runs:"
		sed 's/^/      /' "$tmp/probe"
		echo "      (a seccomp profile blocks io_uring_*: start the container with --security-opt"
		echo "      seccomp=unconfined, and on an SELinux host --security-opt label=disable;"
		echo "      GYR_CONTAINER_URING names the container for this leg alone)"
	else
		echo "uring: linux-aarch64: $(cat "$tmp/probe")"
		GYR_CONTAINER=$container
		leg linux-io_uring linux-aarch64 "$lhow"
		ops linux-io_uring linux-aarch64
		batch linux-aarch64
	fi
	container=$plain
	GYR_CONTAINER=$plain
	leg linux-epoll linux-aarch64 "$lhow" --wake epoll
	ops linux-epoll linux-aarch64 --wake epoll
	batch linux-aarch64 --wake epoll
fi

if [ "${UPDATE:-0}" = 1 ] && [ -s "$tmp/results" ]; then
	{
		sed -n '/^#/p' "$here/results.txt"
		# each leg's line: this run's, else the file's
		for k in "linux-aarch64 *io_uring" "linux-aarch64 *epoll" "macos-aarch64 *kqueue"; do
			if grep -q "^$k " "$tmp/results"; then
				grep "^$k " "$tmp/results"
			else
				grep "^$k " "$here/results.txt"
			fi
		done
	} >"$tmp/new"
	if ! cmp -s "$tmp/new" "$here/results.txt"; then
		cp "$tmp/new" "$here/results.txt"
		echo "UPDATED test/uring/results.txt"
	fi
fi
echo "uring: $fail failed"
[ "$fail" -eq 0 ]
