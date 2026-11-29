#!/bin/sh
# std.encoding's throughput on this machine (docs/encoding.md §8): json.gyr
# and toml.gyr built natively with opt = "speed" and run RUNS times each
# (default 5), the best MB/s of each printed; with UPDATE=1 written into
# this machine's section of bench/encoding/results.md (MACHINE names it,
# default the host's hardware model). Never under Rosetta or QEMU.
#
#   sh bench/encoding/run.sh GYR ROOT

set -u
gyr=$1
root=$2
RUNS=${RUNS:-5}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-encbench.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

case $(uname -s)-$(uname -m) in
Darwin-arm64) host=macos-aarch64 ;;
Linux-aarch64 | Linux-arm64) host=linux-aarch64 ;;
Linux-x86_64) host=linux-x86_64 ;;
*) echo "skip  no native host here"; exit 0 ;;
esac

fail=0
for p in json toml; do
	if ! (cd "$root" && "$gyr" build --host "$host" "bench/encoding/$p.gyr" -o "$tmp/$p") >"$tmp/$p.build" 2>&1; then
		cat "$tmp/$p.build"
		echo "FAIL  $p: does not build"
		fail=1
		continue
	fi
	best=0
	line=
	k=0
	while [ "$k" -lt "$RUNS" ]; do
		if ! out=$("$tmp/$p"); then
			echo "$out"
			echo "FAIL  $p: run $k"
			fail=1
			break
		fi
		mbs=$(printf '%s\n' "$out" | sed -n 's/.*, \([0-9]*\) MB\/s$/\1/p')
		if [ "${mbs:-0}" -gt "$best" ]; then
			best=$mbs
			line=$out
		fi
		k=$((k + 1))
	done
	echo "ok    $line (best of $RUNS)"
	eval "best_$p=\$best"
	eval "line_$p=\$line"
done
[ "$fail" -eq 0 ] || exit 1

if [ "${UPDATE:-0}" = 1 ]; then
	machine=${MACHINE:-$(sysctl -n machdep.cpu.brand_string 2>/dev/null || uname -m)}
	res="$root/bench/encoding/results.md"
	[ -f "$res" ] || printf '# std.encoding throughput\n\nWritten by `UPDATE=1 sh bench/encoding/run.sh build/gyr .` (docs/encoding.md §8): the best of %s runs, MB/s of a whole parse (every byte checked, the tape or tree built) and a lookup per record.\n' "$RUNS" >"$res"
	# this machine's section replaced, the others kept
	awk -v m="## $machine ($host)" 'BEGIN { skip = 0 } /^## / { skip = ($0 == m) } !skip' "$res" >"$tmp/res"
	{
		cat "$tmp/res"
		echo
		echo "## $machine ($host)"
		echo
		echo "| program | input | MB/s |"
		echo "|---|---|---|"
		echo "| json.gyr | $(printf '%s' "$line_json" | sed 's/: .*//; s/^json //') | $best_json |"
		echo "| toml.gyr | $(printf '%s' "$line_toml" | sed 's/: .*//; s/^toml //') | $best_toml |"
	} >"$res"
	echo "wrote $res"
fi
