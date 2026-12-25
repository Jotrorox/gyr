#!/bin/sh
# The kernel half of test/hal_linux/run.sh (docs/hal_linux.md §6), run as
# root on a Linux AArch64 machine that can load modules: the podman
# machine's VM (`podman machine ssh`), or a CI runner. BIN is a directory
# the machine sees at the same path, holding the programs run.sh built for
# linux-aarch64: stub, aht20, aht20_async, gpio, gpio_epoll.
#
# gpio-sim: a chip of eight lines made in configfs; gpio (io_uring) and
# gpio_epoll run against it, each line they print answered once the
# simulated line is checked or moved through sysfs. i2c-stub: loaded with a
# device at 0x38, its registers written by stub, the AHT20 driver's reading
# made by aht20 (no executor) and aht20_async (from tasks); then loaded
# again with its device at 0x39, nothing at the AHT20's address. What is
# printed is compared by run.sh with kernel.expected.
#
# A module this script loaded is unloaded at its end (and gpio-sim's chip
# removed), on every path; a module that was loaded before is unloaded
# first, so the parameters are this script's. Runs of several worktrees
# share the machine: a lock (flock) keeps them one at a time.
#
# usage: sh test/hal_linux/vm.sh ROOT BIN      (exit 77: skipped, a line says why)
set -u

root=$1
bin=$2
. "$root/test/timeout.sh"

if [ "$(id -u)" != 0 ]; then
	echo "hal_linux: skipped: not root on the Linux machine"
	exit 77
fi
if [ ! -x "$bin/gpio" ]; then
	echo "hal_linux: skipped: the Linux machine does not see $bin"
	exit 77
fi
for m in gpio-sim i2c-stub i2c-dev; do
	if ! modprobe -n "$m" 2>/dev/null; then
		echo "hal_linux: skipped: this kernel ($(uname -r)) has no module $m"
		exit 77
	fi
done

exec 8>/run/gyr-hal-linux.lock
if command -v flock >/dev/null 2>&1; then
	flock -w 300 8 || { echo "hal_linux: the lock /run/gyr-hal-linux.lock was held for 300 s"; exit 1; }
fi

cfg=/sys/kernel/config/gpio-sim/gyr-hal-$$
t=$(mktemp -d /tmp/gyr-hal.XXXXXX)
had_sim=0
had_stub=0
had_dev=0
lsmod | grep -q '^gpio_sim ' && had_sim=1
lsmod | grep -q '^i2c_stub ' && had_stub=1
lsmod | grep -q '^i2c_dev ' && had_dev=1

cleanup() {
	if [ -d "$cfg" ]; then
		echo 0 >"$cfg/live" 2>/dev/null
		rmdir "$cfg/gpio-bank0" "$cfg" 2>/dev/null
	fi
	if [ "$had_sim" = 0 ] && [ -z "$(ls /sys/kernel/config/gpio-sim 2>/dev/null)" ]; then
		rmmod gpio_sim 2>/dev/null
	fi
	rmmod i2c_stub 2>/dev/null
	[ "$had_dev" = 0 ] && rmmod i2c_dev 2>/dev/null
	rm -rf "$t"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

fail() {
	echo "hal_linux: $*"
	exit 1
}

# ---- gpio-sim ---------------------------------------------------------------

modprobe gpio-sim || fail "modprobe gpio-sim failed"
mountpoint -q /sys/kernel/config || mount -t configfs none /sys/kernel/config
mkdir "$cfg" "$cfg/gpio-bank0" || fail "cannot make $cfg"
echo 8 >"$cfg/gpio-bank0/num_lines"
echo 1 >"$cfg/live" || fail "gpio-sim's chip did not go live"
chip=$(cat "$cfg/gpio-bank0/chip_name")
sim=/sys/devices/platform/$(cat "$cfg/dev_name")/$chip
[ -e "$sim/sim_gpio0/value" ] || fail "no $sim/sim_gpio0/value"

# gpio_run PROGRAM: the program against the chip, its lines and the
# script's checks between them, indented
gpio_run() {
	rm -f "$t/in" "$t/out"
	mkfifo "$t/in" "$t/out"
	bounded 30 "$bin/$1" "/dev/$chip" <"$t/in" >"$t/out" 2>&1 &
	pid=$!
	exec 3>"$t/in" 4<"$t/out"
	while IFS= read -r line <&4; do
		echo "  $line"
		case $line in
		"line 0: low" | "line 0: high")
			echo "  sysfs: sim_gpio0/value $(cat "$sim/sim_gpio0/value")"
			echo >&3
			;;
		"line 1: input"*)
			echo "  sysfs: sim_gpio1/value $(cat "$sim/sim_gpio1/value")"
			echo >&3
			;;
		"line 1: waiting for a rising edge")
			echo pull-up >"$sim/sim_gpio1/pull"
			echo "  sysfs: pull-up into sim_gpio1/pull"
			;;
		"line 1: waiting for a falling edge")
			echo pull-down >"$sim/sim_gpio1/pull"
			echo "  sysfs: pull-down into sim_gpio1/pull"
			;;
		"line 1: rising edge"*)
			echo >&3
			;;
		esac
	done
	exec 3>&- 4<&-
	reap "$pid" 30
	echo "  $1: exit $?"
}

echo "gpio-sim: a chip of 8 lines"
echo 'pull-down' >"$sim/sim_gpio1/pull"
echo "gpio (io_uring):"
gpio_run gpio
echo "gpio (epoll):"
echo 'pull-down' >"$sim/sim_gpio1/pull"
gpio_run gpio_epoll

# ---- i2c-stub -----------------------------------------------------------------

modprobe i2c-dev || fail "modprobe i2c-dev failed"
# stub_load ADDR: i2c-stub with its device at ADDR; $bus its adapter
stub_load() {
	rmmod i2c_stub 2>/dev/null
	modprobe i2c-stub "chip_addr=$1" || fail "modprobe i2c-stub chip_addr=$1 failed"
	bus=
	for a in /sys/bus/i2c/devices/i2c-*; do
		if [ "$(cat "$a/name" 2>/dev/null)" = "SMBus stub driver" ]; then
			bus=/dev/${a##*/}
		fi
	done
	[ -n "$bus" ] || fail "no adapter named 'SMBus stub driver'"
	n=0
	while [ ! -e "$bus" ] && [ "$n" -lt 50 ]; do
		sleep 0.1
		n=$((n + 1))
	done
}

# run NAME ARGS...: a program, its output and exit status indented
run() {
	p=$1
	shift
	bounded 30 "$bin/$p" "$@" >"$t/o" 2>&1 </dev/null
	code=$?
	sed 's/^/  /' "$t/o"
	echo "  $p: exit $code"
}

stub_load 0x38
echo "i2c-stub: a device at 0x38"
# Register 1 is the initial status. The next seven bytes are the
# frames in std/drivers/aht20/tests/sim.gyr. Write register 0 last
# to position the stub for the driver's first receive-byte.
echo "aht20, 23.5 C and 45 %RH in the registers:"
run stub "$bus" 38 1=18 2=18 3=73 4=33 5=35 6=e1 7=48 8=54 0=00
run aht20 "$bus"
echo "aht20, wrong frame CRC:"
run stub "$bus" 38 8=55 0=00
run aht20 "$bus"
echo "aht20, -10.25 C and 80 %RH:"
run stub "$bus" 38 2=18 3=cc 4=cc 5=d3 6=2e 7=14 8=1a 0=00
run aht20 "$bus"
echo "aht20_async, 23.5 C and 45 %RH:"
run stub "$bus" 38 2=18 3=73 4=33 5=35 6=e1 7=48 8=54 0=00
run aht20_async "$bus"
stub_load 0x39
echo "i2c-stub: a device at 0x39, nothing at 0x38"
run aht20 "$bus"
exit 0
