#!/bin/sh
# std.os and the host's executor, run (docs/os.md §11, docs/exec.md §16):
# on each host that runs here (both AArch64 hosts and Linux on x86-64), the programs of this directory
# built and run with `gyr run`, their stdout, stderr and exit status (in
# the golden runner's format) against CASE.HOST.expected; http/http.gyr, the
# Phase 3 web server's serve lines on std.net's host implementation (and
# those lines compared with test/http/gate/net.gyr's: the same, unchanged);
# and proj/'s tests through `gyr test --host HOST` against
# proj.HOST.expected; on linux-aarch64 the programs that wait in the wake
# source again, built with --wake epoll (io_uring is the manifest's
# first), against the same lines. macos-aarch64 runs natively on an Apple
# silicon Mac; linux-aarch64 natively on Linux on AArch64, else in the
# container GYR_CONTAINER names (docs/host.md §10), which must let the
# program make an io_uring (docs/os.md §3.4: --security-opt
# seccomp=unconfined, and label=disable on an SELinux host). A host that can run neither way
# is skipped with a line. The cases are golden `gyr check` cases as well
# (and the err_*.gyr ones only that). idle.gyr's measurement is logged.
#
# usage: sh test/os/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/os
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-os.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0

# golden NAME DIR CMD...: CMD run in DIR, against $here/NAME
golden() {
	name=$1
	dir=$2
	shift 2
	(cd "$dir" && bounded 300 "$@") </dev/null >"$tmp/out" 2>"$tmp/err"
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

# The web server's serve lines are the ESP32-C3 gate's, unchanged.
sed -n '/^\/\/ ---- serve:/,/^\/\/ ---- end serve/p' "$root/test/http/gate/net.gyr" >"$tmp/gate"
sed -n '/^\/\/ ---- serve:/,/^\/\/ ---- end serve/p' "$here/http/http.gyr" >"$tmp/host"
if [ -s "$tmp/gate" ] && cmp -s "$tmp/gate" "$tmp/host"; then
	echo "os: http/http.gyr serves with test/http/gate/net.gyr's $(wc -l <"$tmp/gate" | tr -d ' ') lines"
else
	echo "FAIL test/os/http/http.gyr's serve lines are not test/http/gate/net.gyr's"
	diff "$tmp/gate" "$tmp/host" | sed 's/^/  /'
	fail=$((fail + 1))
fi

# the programs, each run on each host
cases="supervise idle ticks sleep echo peer files mmap memory pipe dir udp netudp wall sigint sigexec sigterm watch"
for h in macos-aarch64 linux-aarch64 linux-x86_64; do
	# how h runs here: natively, in GYR_CONTAINER (Linux on AArch64) or in
	# GYR_CONTAINER_AMD64 (Linux on x86-64, under QEMU: no io_uring there,
	# so only --wake epoll runs, docs/os.md §3.4)
	wake=
	if [ "$h" = "$native" ]; then
		:
	elif [ "$h" = linux-aarch64 ] && [ -n "${GYR_CONTAINER:-}" ]; then
		:
	elif [ "$h" = linux-x86_64 ] && [ -n "${GYR_CONTAINER_AMD64:-}" ]; then
		wake="--wake epoll"
		echo "os: linux-x86_64 in GYR_CONTAINER_AMD64 (QEMU has no io_uring): built with --wake epoll"
	else
		echo "os: $h skipped: not this machine, and no container for it"
		continue
	fi
	for c in $cases; do
		golden "$c.$h.expected" "$here" "$gyr" run --host "$h" $wake --until 20s "$c.gyr"
	done
	# (a container does not pass the variable on: the x86-64 leg's golden in
	# one is args.linux-x86_64.container.expected)
	an=args.$h.expected
	[ -n "$wake" ] && an=args.$h.container.expected
	GYR_OS_ARG="set by run.sh" golden "$an" "$here" "$gyr" run --host "$h" $wake args.gyr \
		-- one "two words"
	golden "http.$h.expected" "$here/http" "$gyr" run --host "$h" $wake --until 20s http.gyr
	golden "pool.$h.expected" "$here/pool" "$gyr" run --host "$h" $wake --until 20s pool.gyr
	# the measurement, for the log
	(cd "$here" && bounded 120 "$gyr" run --host "$h" $wake --until 20s idle.gyr -- -v) </dev/null 2>&1 |
		sed -n "s/^slept/os: $h: idle.gyr slept/p"
	[ -z "$wake" ] && golden "proj.$h.expected" "$here/proj" "$gyr" test --host "$h" --until 20s
	# Linux's other wake source (docs/os.md §3.3): what waits in it, built
	# with --wake epoll, against the same lines as on io_uring
	if [ "$h" != macos-aarch64 ] && [ -z "$wake" ]; then
		for c in idle ticks sleep echo peer pipe udp netudp sigint sigexec sigterm watch; do
			golden "$c.$h.expected" "$here" "$gyr" run --host "$h" --wake epoll --until 20s "$c.gyr"
		done
		golden "http.$h.expected" "$here/http" "$gyr" run --host "$h" --wake epoll --until 20s http.gyr
		golden "pool.$h.expected" "$here/pool" "$gyr" run --host "$h" --wake epoll --until 20s pool.gyr
	fi
done
# Windows (docs/windows.md §8): through the runner GYR_WINDOWS names
# (test/windows/remote.sh over ssh), on the IOCP wake source. The programs
# that name /tmp run from a copy whose paths are the run's directory;
# files.gyr and pipe.gyr have Windows twins in windows/, whose children are
# cmd.exe's, and proj/ has windows/proj/; sigexec.gyr and sigterm.gyr too,
# whose child is the program itself, sending its parent the signals
# through the events the runtime makes (docs/windows.md §5.5); and
# windows/sigbreak.gyr sends its console's process group Ctrl+Break and
# Ctrl+C (GenerateConsoleCtrlEvent).
if [ -n "${GYR_WINDOWS:-}" ]; then
	h=windows-x86_64
	mkdir -p "$tmp/win"
	for c in dir mmap watch; do
		sed 's|"/tmp/gyr-os|"gyr-os|' "$here/$c.gyr" >"$tmp/win/$c.gyr"
	done
	for c in idle ticks sleep echo peer udp netudp wall sigint memory; do
		golden "$c.$h.expected" "$here" "$gyr" run --host "$h" --until 20s "$c.gyr"
	done
	for c in dir mmap watch; do
		golden "$c.$h.expected" "$tmp/win" "$gyr" run --host "$h" --until 20s "$c.gyr"
	done
	for c in files pipe sigexec sigterm; do
		golden "windows/$c.$h.expected" "$here/windows" "$gyr" run --host "$h" --until 20s "$c.gyr"
	done
	# the console's control events to the process group: only where the image
	# has a console of its own, the runner's (the plain path's would reach
	# the ssh session's PowerShell too)
	if [ -n "${GYR_WIN_PORT:-}" ]; then
		golden "windows/sigbreak.$h.expected" "$here/windows" "$gyr" run --host "$h" --until 20s sigbreak.gyr
	else
		echo "os: windows-x86_64: sigbreak.gyr not run: the plain path's image shares the ssh session's console (GYR_WIN_PORT: the runner's, docs/windows.md §6.2)"
	fi
	golden "args.$h.expected" "$here" "$gyr" run --host "$h" args.gyr -- one "two words" 'q"uote' 'back\slash'
	golden "http.$h.expected" "$here/http" "$gyr" run --host "$h" --until 20s http.gyr
	golden "pool.$h.expected" "$here/pool" "$gyr" run --host "$h" --until 20s pool.gyr
	golden "windows/proj.$h.expected" "$here/windows/proj" "$gyr" test --until 20s
else
	echo "os: windows-x86_64 skipped: GYR_WINDOWS names no Windows machine (docs/windows.md §6)"
fi

echo "os: $ran runs, $fail differ"
[ "$fail" -eq 0 ]
