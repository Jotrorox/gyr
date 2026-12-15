#!/bin/sh
# uapi.txt made again from the kernel's headers (docs/hal_linux.md §2):
# uapi.c built for Linux AArch64 by a C compiler (LINUX_CC, else zig cc
# -target aarch64-linux-musl, whose kernel headers are the kernel's uapi),
# run (natively on Linux AArch64, else in GYR_CONTAINER), its output
# compared with uapi.txt, which layout.gyr's run must print (run.sh). Not in
# the suite: it needs the compiler. UPDATE=1 rewrites uapi.txt.
#
# usage: sh test/hal_linux/uapi.sh ROOT
set -eu

root=$1
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/hal_linux
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-uapi.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

if [ -n "${LINUX_CC:-}" ]; then
	$LINUX_CC -static -O1 "$here/uapi.c" -o "$tmp/uapi"
elif command -v zig >/dev/null 2>&1; then
	zig cc -target aarch64-linux-musl -static -O1 "$here/uapi.c" -o "$tmp/uapi"
else
	echo "uapi: skipped: no LINUX_CC and no zig"
	exit 0
fi
if [ "$(uname -s) $(uname -m)" = "Linux aarch64" ]; then
	"$tmp/uapi" >"$tmp/out"
elif [ -n "${GYR_CONTAINER:-}" ]; then
	cmd=$(printf '%s' "$GYR_CONTAINER" | sed "s|{dir}|$tmp|g; s|{name}|uapi|g; s|{image}|$tmp/uapi|g")
	sh -c "$cmd" >"$tmp/out"
else
	echo "uapi: skipped: not Linux AArch64, and no GYR_CONTAINER"
	exit 0
fi
if [ "${UPDATE:-0}" = 1 ]; then
	cp "$tmp/out" "$here/uapi.txt"
	echo "uapi: uapi.txt written"
elif diff -u "$here/uapi.txt" "$tmp/out"; then
	echo "uapi: the kernel's headers agree with uapi.txt"
else
	echo "uapi: uapi.txt differs from the kernel's headers"
	exit 1
fi
