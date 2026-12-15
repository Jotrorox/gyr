#!/bin/sh
# Host DX end-to-end checks: fmt.print/println/eprint/eprintln/try_print/try_println,
# fmt.push/format_into, format specifiers, native host auto-default in `gyr run`,
# stdio.read_line (LF + CRLF), os.file/path/env/process/strerror.
#
# usage: sh test/os/dx/run.sh GYR ROOT
set -u

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/os/dx
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-dx.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

native=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") native=macos-aarch64 ;;
"Linux aarch64") native=linux-aarch64 ;;
"Linux x86_64") native=linux-x86_64 ;;
esac

fail=0
ran=0

cat <<'EOF' >"$tmp/hello.want"
hello, world

num=42 hex=0x002a pi=3.14
try=true
L1: alpha
L2: beta
L3: gamma
--- stderr
err: -7
--- exit 0
EOF

cat <<'EOF' >"$tmp/dx.want"
dx ok
--- exit 0
EOF

check_out() {
	label=$1
	want=$2
	actual=$3
	ran=$((ran + 1))
	if ! diff -u "$want" "$actual" >"$tmp/diff"; then
		echo "FAIL os:dx $label differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

run_hello() {
	label=$1
	shift
	printf 'alpha\nbeta\r\ngamma' >"$tmp/in"
	bounded 120 "$@" <"$tmp/in" >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	check_out "$label" "$tmp/hello.want" "$tmp/actual"
}

run_dx() {
	label=$1
	shift
	GYR_DX_TEST_ENV=ok123 bounded 120 "$@" </dev/null >"$tmp/out" 2>"$tmp/err"
	code=$?
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	check_out "$label" "$tmp/dx.want" "$tmp/actual"
}

if [ -n "$native" ]; then
	# Native auto-default (no --host flag!)
	run_hello "hello (native auto)" "$gyr" run "$here/hello.gyr"
	run_dx "dx (native auto)" "$gyr" run "$here/dx.gyr"
	if [ "$native" != linux-x86_64 ]; then
		run_dx "dx (native --check-roots)" "$gyr" run --host "$native" --check-roots "$here/dx.gyr"
	fi
else
	echo "os:dx: native host skipped (unsupported host)"
fi

if [ "$native" != linux-aarch64 ] && [ -n "${GYR_CONTAINER:-}" ]; then
	run_dx "dx (linux-aarch64 container)" "$gyr" run --host linux-aarch64 "$here/dx.gyr"
fi

# Cross-compile check for all four host targets (ensures every sys/env backend builds cleanly).
for h in macos-aarch64 linux-aarch64 linux-x86_64 windows-x86_64; do
	ran=$((ran + 1))
	if ! bounded 120 "$gyr" build --host "$h" "$here/dx.gyr" -o "$tmp/dx-$h" >"$tmp/b.out" 2>&1; then
		echo "FAIL os:dx cross-build $h"
		cat "$tmp/b.out" | sed 's/^/  /'
		fail=$((fail + 1))
	fi
done

echo "os:dx: $ran checks, $fail failed"
exit $fail
