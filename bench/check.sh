#!/bin/sh
# The speed of `gyr check` (docs/tools.md §3): doc.pdf's target "gyr
# check ≤ 300 ms", so that it can run on every save. It is measured on the
# two largest things the tree type-checks: the hardware acceptance
# program (test/hw/attiny85/accept) and, for each part with a manifest,
# a program that uses every module of std/ (the library a program can load,
# so an upper bound for what any program of the tree loads). Each time is
# the median of 5 batches of 10 runs (`time -p`, whose resolution of 10 ms
# is 1 ms per run), so a slow or busy CI runner does not fail it by one
# outlier.
#
#   bench/check.sh            measure; fail (exit 1) above the limit
#   UPDATE=1 bench/check.sh   also rewrite bench/check.txt with the numbers
#
# CI runs it (the job check-speed). env: GYR  the gyr binary (default:
# built into build-bench/ by meson); LIMIT_MS (default 300).

set -u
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

# The program of every std module for part $1, in $tmp/all_$1.gyr: each
# directory of std/ that holds .gyr files is a module (tests/ and examples/
# directories are not, nor are the device manifests, which --target
# loads; a driver package is its src/, `use drivers.NAME`); a module
# written for another part (it uses hal.devices.OTHER) is left out.
all_std() {
	f=$tmp/all_$1.gyr
	echo "// every module of std/ for the $1 (bench/check.sh)" >"$f"
	n=0
	for d in $(find std -name '*.gyr' -type f ! -path '*/tests/*' ! -path '*/examples/*' |
		sed 's|/[^/]*$||' | sort -u); do
		case $d in std/hal/devices/*) continue ;; esac
		if grep -h '^use hal\.devices\.' "$d"/*.gyr | grep -v "hal\.devices\.$1" >/dev/null; then
			continue
		fi
		# the PIO engine names its part's registers through the device
		# prelude: only for a part with PIO programs (CAPS.programs)
		case $d in std/hal/engines/pio*)
			"$GYR" device list --std "$root/std" 2>/dev/null | grep "^$1 " | grep -q 'programs = pio' ||
				continue ;;
		esac
		# a module that names a capability (`pub const REQUIRES: Str = "dma"`,
		# docs/dma.md §7): only for a part whose CAPS has it
		req=$(sed -n 's/^pub const REQUIRES: Str = "\(.*\)"$/\1/p' "$d"/*.gyr | head -n 1)
		if [ -n "$req" ] && ! "$GYR" device list --std "$root/std" 2>/dev/null | grep "^$1 " |
			grep -q "[ ,]$req\(,\|$\)"; then
			continue
		fi
		n=$((n + 1))
		# a package (a driver: gyr.toml and src/) is the module of its src/
		[ -f "${d%/src}/gyr.toml" ] && d=${d%/src}
		echo "use $(echo "${d#std/}" | tr / .) as m$n" >>"$f"
	done
	printf '\nfn main() -> never { loop {} }\n' >>"$f"
}

# The median, in ms per run, of 5 batches of 10 runs of: gyr check ARGS
# (in directory $1). Fails the script if the check reports anything.
measure() {
	dir=$1
	shift
	if ! (cd "$dir" && "$GYR" check "$@" >"$tmp/out" 2>&1); then
		echo "check.sh: gyr check $* (in $dir) failed:" >&2
		cat "$tmp/out" >&2
		exit 2
	fi
	: >"$tmp/times"
	for b in 1 2 3 4 5; do
		( cd "$dir" && time -p sh -c '
			for i in 1 2 3 4 5 6 7 8 9 10; do "$0" check "$@" >/dev/null 2>&1; done' \
			"$GYR" "$@" ) 2>&1 >/dev/null | awk '$1 == "real" { print $2 * 100 }' >>"$tmp/times"
	done
	sort -n "$tmp/times" | awk 'NR == 3 { printf "%d\n", $1 + 0.5 }'
}

fail=0
: >"$tmp/table"
row() {
	what=$1
	ms=$2
	case $ms in
		""|*[!0-9]*) echo "check.sh: no time for $what" >&2; fail=1; return ;;
	esac
	printf '%-44s %4s ms\n' "$what" "$ms" >>"$tmp/table"
	if [ "$ms" -gt "$limit" ]; then
		echo "check.sh: gyr check of $what takes $ms ms, more than $limit ms" >&2
		fail=1
	fi
}

row "test/hw/attiny85/accept" "$(measure test/hw/attiny85/accept src/main.gyr)"
for part in $(ls std/hal/devices); do
	all_std "$part"
	row "all of std/ for the $part" "$(measure "$tmp" --target "$part" "all_$part.gyr")"
done
cat "$tmp/table"
if [ "${UPDATE:-0}" = 1 ]; then
	{
		echo "# gyr check, median ms per run (bench/check.sh); the limit is $limit ms"
		cat "$tmp/table"
	} >"$table"
	echo "check.sh: wrote $table"
fi
[ "$fail" -eq 0 ] && echo "check.sh: every gyr check within $limit ms"
exit $fail
