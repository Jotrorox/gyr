#!/bin/sh
# hal.linux, the hosted HAL (docs/hal_linux.md §6), on linux-aarch64:
#
# - layout.gyr: the HAL's ioctl numbers, struct sizes and offsets and flags,
#   run (natively on Linux AArch64, else in GYR_CONTAINER through `gyr
#   run`), against uapi.txt, what uapi.c prints from the kernel's headers;
# - uart.gyr: hal.linux.tty over a pseudo-terminal pair, built for io_uring
#   and for epoll and under --check-roots, against uart.linux-aarch64.expected
#   (no kernel module needed);
# - the kernel devices: gpio.gyr against gpio-sim's chip and the SHT40
#   driver against i2c-stub (sht40.gyr, sht40_async.gyr, stub.gyr), built here
#   and run as root by vm.sh on a Linux AArch64 machine that can load
#   modules, against kernel.expected. That machine is GYR_HAL_VM, a
#   command prefix that runs `sh vm.sh ROOT BIN` as root there and sees
#   this tree and the temporary directory at the same paths (`podman
#   machine ssh sudo` on a Mac, `sudo -n` on CI's arm64 runner); without
#   it, `sudo -n` on Linux AArch64, else `podman machine ssh sudo` when the
#   podman machine answers. Skipped with a line where there is none, or
#   where its kernel lacks gpio-sim or i2c-stub (vm.sh exits 77), unless
#   GYR_HAL_REQUIRED=1 (CI's hal-linux job), which makes a skip a failure.
#
# usage: sh test/hal_linux/run.sh GYR ROOT     (UPDATE=1 rewrites the goldens)
set -u   # not -e: test/timeout.sh's bounded ends with a wait that fails

gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
here=$root/test/hal_linux
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-hal.XXXXXX")
case $tmp in /* | [A-Za-z]:/*) ;; *) tmp=$(pwd)/$tmp ;; esac
trap 'rm -rf "$tmp"' EXIT

fail=0
ran=0

# check NAME ACTUAL: ACTUAL against $here/NAME
check() {
	ran=$((ran + 1))
	if [ "${UPDATE:-0}" = 1 ]; then
		if [ ! -f "$here/$1" ] || ! cmp -s "$here/$1" "$2"; then
			cp "$2" "$here/$1"
			echo "UPDATED test/hal_linux/$1"
		fi
	elif ! diff -u "$here/$1" "$2" >"$tmp/diff"; then
		echo "FAIL test/hal_linux/$1 differs"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
}

# GYR_HAL_REQUIRED=1 (CI's hal-linux job): a skipped kernel half fails
skipped() {
	if [ "${GYR_HAL_REQUIRED:-0}" = 1 ]; then
		echo "FAIL the kernel half was skipped, and GYR_HAL_REQUIRED=1"
		fail=$((fail + 1))
	fi
}

native=0
[ "$(uname -s) $(uname -m)" = "Linux aarch64" ] && native=1

# ---- in a container: the layout and the pseudo-terminal -----------------------

if [ "$native" = 1 ] || [ -n "${GYR_CONTAINER:-}" ]; then
	(cd "$here" && bounded 120 "$gyr" run --host linux-aarch64 --until 30s layout.gyr) \
		</dev/null >"$tmp/layout" 2>&1
	echo "--- exit $?" >>"$tmp/layout"
	{
		cat "$here/uapi.txt"
		echo "--- exit 0"
	} >"$tmp/uapi"
	ran=$((ran + 1))
	if ! diff -u "$tmp/uapi" "$tmp/layout" >"$tmp/diff"; then
		echo "FAIL test/hal_linux/layout.gyr against uapi.txt (the kernel's headers):"
		sed '1,2d; s/^/  /' "$tmp/diff"
		fail=$((fail + 1))
	fi
	# plain and under --check-roots (silent: the same output)
	for how in "--wake io_uring" "--wake epoll" "--check-roots"; do
		(cd "$here" && bounded 120 "$gyr" run --host linux-aarch64 $how --until 30s uart.gyr) \
			</dev/null >"$tmp/uart" 2>&1
		echo "--- exit $?" >>"$tmp/uart"
		check uart.linux-aarch64.expected "$tmp/uart"
	done
else
	echo "hal_linux: layout and uart skipped: not Linux AArch64, and no GYR_CONTAINER"
fi

# ---- on a Linux machine that loads modules: gpio-sim and i2c-stub ---------------

vm=${GYR_HAL_VM:-}
if [ -z "$vm" ]; then
	if [ "$native" = 1 ] && sudo -n true 2>/dev/null; then
		vm="sudo -n"
	elif command -v podman >/dev/null 2>&1 && bounded 30 podman machine ssh true </dev/null >/dev/null 2>&1; then
		vm="podman machine ssh sudo"
	fi
fi
if [ -z "$vm" ]; then
	echo "hal_linux: gpio-sim and i2c-stub skipped: no Linux machine to load them on (GYR_HAL_VM)"
	skipped
else
	mkdir "$tmp/bin"
	built=1
	for p in stub sht40 sht40_async gpio; do
		"$gyr" build --host linux-aarch64 "$here/$p.gyr" -o "$tmp/bin/$p" >"$tmp/build" 2>&1 \
			|| { echo "FAIL building $p.gyr:"; sed 's/^/  /' "$tmp/build"; built=0; }
	done
	"$gyr" build --host linux-aarch64 --wake epoll "$here/gpio.gyr" -o "$tmp/bin/gpio_epoll" >"$tmp/build" 2>&1 \
		|| { echo "FAIL building gpio.gyr for epoll:"; sed 's/^/  /' "$tmp/build"; built=0; }
	if [ "$built" = 0 ]; then
		fail=$((fail + 1))
	else
		# $vm is a command prefix: split into words on purpose
		bounded 400 $vm sh "$here/vm.sh" "$root" "$tmp/bin" </dev/null >"$tmp/kernel" 2>&1
		code=$?
		if [ "$code" = 77 ]; then
			cat "$tmp/kernel"
			skipped
		else
			echo "--- exit $code" >>"$tmp/kernel"
			check kernel.expected "$tmp/kernel"
			[ "$code" = 0 ] && echo "hal_linux: gpio-sim and i2c-stub on $(bounded 30 $vm uname -r </dev/null 2>/dev/null)"
		fi
	fi
fi

echo "hal_linux: $ran compared, $fail differ"
[ "$fail" -eq 0 ]
