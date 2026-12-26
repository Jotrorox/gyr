#!/bin/sh
# The speed of `gyr check` (docs/tools.md §3): doc.pdf's target "gyr
# check ≤ 300 ms", so that it can run on every save. It is measured on the
# two largest things the tree type-checks: the hardware acceptance
# program (test/hw/attiny85/accept) and, for each part with a manifest,
# a program importing the standard library modules for that device. Each time is
# the fastest of 10 interleaved batches of 3 runs. Contention on a shared
# runner can slow several batches in a row. Use the best batch for the
# limit and also report the median so that variability stays visible.
#
#   bench/check.sh            measure; fail (exit 1) above the limit
#   UPDATE=1 bench/check.sh   also rewrite bench/check.txt with the numbers
#
# CI runs it (the job check-speed). env: GYR  the gyr binary (default:
# built into build-bench/ by meson); LIMIT_MS (default 300).

set -u
export LC_ALL=C
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2
limit=${LIMIT_MS:-300}
table=bench/check.txt

if [ -z "${GYR:-}" ]; then
	. "$root/test/meson.sh"
	meson_build "$root/build-bench" || { echo "check.sh: build failed" >&2; exit 2; }
	GYR=$root/build-bench/gyr
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/check.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

# The device loader selects manifests and individual hal.accel engines.
# Host backends have no bare-metal implementation. The remaining modules
# are filtered by device capabilities and the peripherals they use.
"$GYR" device list --std "$root/std" >"$tmp/devices" || exit 2
find std -name '*.gyr' -type f ! -path '*/tests/*' ! -path '*/examples/*' |
	sed 's|/[^/]*$||' | sort -u >"$tmp/modules"

all_std() {
	part=$1
	caps=$(grep "^$part " "$tmp/devices") || exit 2
	mkdir "$tmp/$part" || exit 2
	f=$tmp/$part/all_$part.gyr
	echo "// std modules for the $part (bench/check.sh)" >"$f"
	n=0
	while read -r d; do
		case $d in
		std/hal/devices/*|std/hal/hosts/*|std/hal/accel) continue ;;
		std/hal/linux*|std/hal/wasm*|std/thread*|std/os|std/os/*|std/gpu*|std/win|std/win/*) continue ;;
		std/net/src|std/ws/reconnect|std/ws/reconnect/*) case $caps in *'tier 2'*) ;; *) continue ;; esac ;;
		std/drivers/ssd1306/src) case $caps in *'tier 1'*|*'tier 2'*) ;; *) continue ;; esac ;;
		std/http|std/ws|std/ipaddr|std/net/dns) case $caps in *datastacks*) ;; *) continue ;; esac ;;
		# The nRF lacks the RP GPIO interrupt registers and the CPU
		# timer backend that the WS2812 program would use without PIO.
		std/hal/gpio/edge|std/hal/pcint|std/drivers/ws2812/src) [ "$part" != nrf52840 ] || continue ;;
		std/hal/arch/riscv/esp_*) [ "$part" = esp32c3 ] || continue ;;
		std/hal/lp) [ "$part" = esp32c6 ] || continue ;;
		# The synthetic RV32 parts have no I2C controller. The
		# ATtiny85 uses USI, without the interrupt adapter.
		std/hal/i2c) case $part in attiny85|esp32*|nrf52840|rp2040|rp2350) ;; *) continue ;; esac ;;
		std/hal/i2c/irq) case $part in esp32*|nrf52840|rp2040|rp2350) ;; *) continue ;; esac ;;
		std/hal/i2c/deadline) case $part in nrf52840|rp2040|rp2350) ;; *) continue ;; esac ;;
		std/hal/usbjtag) case $part in esp32*) ;; *) continue ;; esac ;;
		std/hal/netdev*) [ -f "std/hal/devices/$part/simnet.gyr" ] || continue ;;
		std/hal/engines/cpu|std/hal/engines/cpu/*)
			grep -q CPU_TIMER_HZ "std/hal/devices/$part"/*.gyr || continue ;;
		std/hal/dma*|std/hal/uart1) case $part in rp2040|rp2350) ;; *) continue ;; esac ;;
		std/hal/engines/pio*)
			case $caps in *'programs = pio'*) ;; *) continue ;; esac ;;
		std/encoding/json|std/encoding/toml|std/hal/engines/msl|std/hal/engines/spirv)
			# Their constants need a usize wider than 16 bits.
			case $caps in *Avr*) continue ;; esac ;;
		esac
		if grep -h '^use hal\.devices\.' "$d"/*.gyr | grep -v "hal\.devices\.$part" >/dev/null; then
			continue
		fi
		req=$(sed -n 's/^pub const REQUIRES: Str = "\(.*\)"$/\1/p' "$d"/*.gyr | head -n 1)
		if [ -n "$req" ]; then
			case "$caps," in *" $req,"*) ;; *) continue ;; esac
		fi
		n=$((n + 1))
		[ -f "${d%/src}/gyr.toml" ] && d=${d%/src}
		echo "use $(echo "${d#std/}" | tr / .) as m$n" >>"$f"
	done <"$tmp/modules"
	printf '\nfn main() -> never { loop {} }\n' >>"$f"

	printf '[std]\nfeatures = { net = ["tls"] }\n' >"$tmp/$part/gyr.toml"
	if [ "$part" = esp32c3 ]; then
		. "$root/test/cparse/vendor/config.sh"
		{
			echo '[c]'
			echo 'headers = ['
			for radio in esp_ble esp_wifi; do
				echo "    \"$root/std/hal/arch/riscv/$radio/include\","
			done
			echo "    \"$root/test/cparse/vendor/hand/esp-idf\","
			for inc in $ESP_DIRS; do
				echo "    \"$root/test/cparse/vendor/esp-idf/components/$inc\","
			done
			echo "    \"$root/test/cparse/vendor/hand/esp-idf/newlib\","
			echo ']'
		} >>"$tmp/$part/gyr.toml"
	fi
}

# Round zero warms the cache and validates the input. Interleave timed
# batches so a short slowdown on a shared runner affects just one sample
# per target. Never count a failed check as a fast sample.
batch() {
	key=$1
	dir=$2
	shift 2
	if [ "$round" = 0 ]; then
		(cd "$dir" && "$GYR" check "$@") >"$tmp/out" 2>&1
	else
		(cd "$dir" && command time -p sh -c '
			for i in 1 2 3; do
				"$0" check "$@" || exit 1
			done' "$GYR" "$@") >"$tmp/out" 2>&1
	fi || {
		echo "check.sh: gyr check $* (in $dir) failed:" >&2
		cat "$tmp/out" >&2
		exit 2
	}
	if [ "$round" != 0 ]; then
		awk '$1 == "real" && $2 ~ /^[0-9]+([.][0-9]+)?$/ { print $2 * 1000 / 3 }' \
			"$tmp/out" >>"$tmp/$key.times"
	fi
}

for round in 0 1 2 3 4 5 6 7 8 9 10; do
	batch accept test/hw/attiny85/accept src/main.gyr
	for device in std/hal/devices/*; do
		part=${device##*/}
		if [ "$round" = 0 ]; then
			all_std "$part"
		fi
		batch "$part" "$tmp/$part" --target "$part" "all_$part.gyr"
	done
done

fail=0
: >"$tmp/table"
row() {
	what=$1
	# For ten batches, average the middle two samples for the median.
	times=$(sort -n "$tmp/$2.times" | awk 'NR == 1 { best = $1 }
		NR == 5 || NR == 6 { median += $1 / 2 }
		END { if (NR == 10) printf "%d %d\n", best + 0.5, median + 0.5 }')
	ms=${times% *}
	case $ms in
		""|*[!0-9]*) echo "check.sh: no time for $what" >&2; fail=1; return ;;
	esac
	printf '%-44s %4s ms  (median %s ms)\n' "$what" "$ms" "${times#* }" >>"$tmp/table"
	if [ "$ms" -gt "$limit" ]; then
		echo "check.sh: gyr check of $what takes $ms ms, more than $limit ms" >&2
		fail=1
	fi
}

row "test/hw/attiny85/accept" accept
for device in std/hal/devices/*; do
	part=${device##*/}
	row "std/ for the $part" "$part"
done
cat "$tmp/table"
if [ "${UPDATE:-0}" = 1 ]; then
	{
		echo "# gyr check, ms per run, fastest batch (bench/check.sh); the limit is $limit ms"
		cat "$tmp/table"
	} >"$table"
	echo "check.sh: wrote $table"
fi
[ "$fail" -eq 0 ] && echo "check.sh: every gyr check within $limit ms"
exit $fail
