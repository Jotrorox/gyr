#!/bin/sh
# The echo server under IOCP (docs/windows.md §8; task 92's Done line "the
# echo server under IOCP", in the shape of task 75's, docs/os.md §3.5):
# test/windows/echo, server and client in one image, on the Windows machine
# GYR_WINDOWS reaches (skipped with a line without one). Gated: the text
# gyr size says ≤ 32 768 bytes (the server's and the client's code
# together), 10 000 connections at once with none refused and every echo
# right, 0 % CPU over the 2 s idle, and a working set ≤ 16 MB (Windows
# counts the system DLLs' pages a process touches, some 4 MB of it before
# a connection). The numbers go to test/windows/echo.results.txt
# (UPDATE=1 rewrites it).
#
# usage: sh test/windows/echo.sh GYR ROOT
set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/windows
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-winecho.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
CONNS=10000
CODE_MAX=32768
RSS_MAX=16384

if [ -z "${GYR_WINDOWS:-}" ]; then
	echo "windows: the echo server skipped: GYR_WINDOWS names no Windows machine (docs/windows.md §6)"
	exit 0
fi
fail=0
flunk() {
	echo "FAIL windows echo: $*"
	fail=1
}
(cd "$here" && "$gyr" size echo) >"$tmp/size" 2>&1
code=$(sed -n 's/^text \([0-9]*\),.*/\1/p' "$tmp/size")
(cd "$here" && bounded 300 "$gyr" run --until 180s echo -- $CONNS) </dev/null >"$tmp/out" 2>"$tmp/err"
rc=$?
sed 's/^/  /' "$tmp/out" "$tmp/err"
line=$(grep '^echo: ' "$tmp/out")
peak=$(printf '%s\n' "$line" | sed -n 's/^echo: \([0-9]*\) connections.*/\1/p')
refused=$(printf '%s\n' "$line" | sed -n 's/.*, \([0-9]*\) refused).*/\1/p')
rss=$(printf '%s\n' "$line" | sed -n 's/.*resident \([0-9]*\) KB.*/\1/p')
idle=$(printf '%s\n' "$line" | sed -n 's/.*ms: \([0-9]*\) us of CPU (\([0-9]*\) %).*/\1 \2/p')
right=$(sed -n 's/^client: \([0-9]*\) connections made, \([0-9]*\) with three echoes right, \([0-9]*\) failed.*/\1 \2 \3/p' "$tmp/out")
[ "$rc" = 0 ] || flunk "exit $rc"
[ -n "$code" ] && [ "$code" -le $CODE_MAX ] || flunk "${code:-no} bytes of code, more than $CODE_MAX"
[ "${peak:-0}" = $CONNS ] && [ "${refused:-1}" = 0 ] || flunk "${peak:-no} connections at once, ${refused:-?} refused"
[ "$right" = "$CONNS $CONNS 0" ] || flunk "the client: ${right:-no line}"
[ "${idle#* }" = 0 ] || flunk "idle: ${idle:-no line} (us, %)"
[ -n "$rss" ] && [ "$rss" -le $RSS_MAX ] || flunk "resident ${rss:-?} KB, more than $RSS_MAX"
res="windows-x86_64 IOCP  code $code B  $peak connections  resident $rss KB  ${idle% *} us of CPU over 2 s idle (${idle#* } %)"
echo "windows: echo: $res"
if [ "$fail" = 0 ] && [ "${UPDATE:-0}" = 1 ]; then
	{
		echo "# test/windows/echo.sh's numbers (docs/windows.md §8), measured $(date -u +%Y-%m-%d) on"
		echo "# Windows Server 2025 (a 4-vCPU VM): the server and its client in one image."
		echo "$res"
	} >"$here/echo.results.txt"
	echo "UPDATED test/windows/echo.results.txt"
fi
exit $fail
