#!/bin/sh
# The build-time gates of Phase 4 task 86 (docs/cache.md §7) on the
# synthetic project of bench/cache/gen.sh (about 100 000 lines): a clean
# build ≤ 8 s, a one-file edit rebuilt ≤ 2 s with the cache warm, and
# mote check ≤ 300 ms (warm). Also measured, for the record: the build
# without the cache, and mote check cold and without the cache.
#
#   sh bench/cache/run.sh [MOTE]           measure; exit 1 over a gate
#   UPDATE=1 sh bench/cache/run.sh [MOTE]  and rewrite this machine's
#                                          section of bench/cache/results.md
#
# MOTE defaults to a mote built by build.sh into build-bench/ (CC: the
# compiler the table names). Builds are the median of 3 runs, mote check
# of 5 batches of 10, as bench/check.sh does (the clock: date's
# nanoseconds where it has them, else time -p).

set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
mote=${1:-}
if [ -z "$mote" ]; then
	OUT="$root/build-bench" "$root/build.sh" || { echo "run.sh: build failed" >&2; exit 2; }
	mote=$root/build-bench/mote
fi
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-gates.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
p=$tmp/synth
lines=$(sh "$root/bench/cache/gen.sh" "$p")
mods=$(ls -d "$p"/src/m[0-9]* | wc -l | tr -d ' ')

# The clock: date's nanoseconds where it has them (GNU), else time -p's
# 10 ms (macOS, whose sh has time; a Debian without /usr/bin/time has
# the former).
case $(date +%s%N) in
*N) nsclock=0 ;;
*) nsclock=1 ;;
esac

# ms CMD...: the wall time of CMD in ms
ms() {
	if [ "$nsclock" = 1 ]; then
		t0=$(date +%s%N)
		"$@" >/dev/null 2>"$tmp/err" || { echo "run.sh: $* failed:" >&2; cat "$tmp/err" >&2; exit 2; }
		t1=$(date +%s%N)
		echo $(((t1 - t0 + 500000) / 1000000))
		return
	fi
	{ time -p "$@" >/dev/null 2>"$tmp/err"; } 2>"$tmp/time" || {
		echo "run.sh: $* failed:" >&2
		cat "$tmp/err" "$tmp/time" >&2
		exit 2
	}
	awk '$1 == "real" { printf "%d\n", $2 * 1000 + 0.5 }' "$tmp/time"
}

median3() {
	printf '%s\n%s\n%s\n' "$1" "$2" "$3" | sort -n | sed -n 2p
}

cd "$p" || exit 2
img=$tmp/synth.elf

# a clean build: no .mote/cache
clean() {
	rm -rf "$p/.mote"
	ms "$mote" build "$p" -o "$img"
}
c1=$(clean)
c2=$(clean)
c3=$(clean)
build_clean=$(median3 "$c1" "$c2" "$c3")

# a one-file edit: a line inserted at the top of the module in the middle
# of the chain, the cache warm from the build before
mid=m$((mods / 2))
edit() {
	{ echo "// edit $1"; cat "$p/src/$mid/$mid.mt"; } >"$tmp/mid.mt"
	cp "$tmp/mid.mt" "$p/src/$mid/$mid.mt"
	ms "$mote" build "$p" -o "$img"
}
"$mote" build "$p" -o "$img" >/dev/null 2>&1
e1=$(edit 1)
e2=$(edit 2)
e3=$(edit 3)
build_edit=$(median3 "$e1" "$e2" "$e3")
"$mote" check "$p" --cache >"$tmp/report" 2>&1
grep -q "^cache: [0-9]* hit, 0 computed" "$tmp/report" || { echo "run.sh: the cache is not warm:" >&2; tail -n 1 "$tmp/report" >&2; exit 2; }
# the edit's report: the edited module alone computed
{ echo "// edit 4"; cat "$p/src/$mid/$mid.mt"; } >"$tmp/mid.mt"
cp "$tmp/mid.mt" "$p/src/$mid/$mid.mt"
"$mote" build "$p" -o "$img" --cache >"$tmp/report" 2>&1
edit_report=$(grep '^cache:' "$tmp/report")

n1=$(ms "$mote" build --no-cache "$p" -o "$img")
n2=$(ms "$mote" build --no-cache "$p" -o "$img")
n3=$(ms "$mote" build --no-cache "$p" -o "$img")
build_none=$(median3 "$n1" "$n2" "$n3")

# mote check: the median of 5 batches of 10 runs, in ms per run
check_ms() {
	: >"$tmp/times"
	for b in 1 2 3 4 5; do
		t=$(ms sh -c 'for i in 1 2 3 4 5 6 7 8 9 10; do "$0" check "$@" >/dev/null 2>&1 || exit 1; done' \
			"$mote" "$@")
		echo "$t" >>"$tmp/times"
	done
	sort -n "$tmp/times" | awk 'NR == 3 { printf "%d\n", $1 / 10 + 0.5 }'
}
"$mote" check "$p" >/dev/null 2>&1 || { echo "run.sh: mote check fails" >&2; exit 2; }
check_warm=$(check_ms "$p")
check_none=$(check_ms --no-cache "$p")
rm -rf "$p/.mote"
check_cold=$(ms "$mote" check "$p")

if [ "$(uname -s)" = Darwin ]; then
	cpu=$(sysctl -n machdep.cpu.brand_string 2>/dev/null)
else
	cpu=$(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo 2>/dev/null | head -n 1)
fi
label="${cpu:-unknown}, $(uname -s) $(uname -m)"
cc=$(${CC:-cc} --version 2>/dev/null | head -n 1)

fail=0
verdict() {   # value limit
	if [ "$1" -le "$2" ]; then echo "within"; else echo "OVER"; fail=1; fi
}
v1=$(verdict "$build_clean" 8000)
v2=$(verdict "$build_edit" 2000)
v3=$(verdict "$check_warm" 300)
[ "$build_clean" -le 8000 ] && [ "$build_edit" -le 2000 ] && [ "$check_warm" -le 300 ] || fail=1
cat >"$tmp/section" <<EOF
## $label

$(date -u +%Y-%m-%d), $("$mote" --version 2>/dev/null | head -n 1), built by $cc.
The project: $mods modules, $lines lines (bench/cache/gen.sh).

| what | ms | gate |
| --- | ---: | --- |
| clean build (no .mote/cache) | $build_clean | ≤ 8000, $v1 |
| one-file edit rebuilt, cache warm | $build_edit | ≤ 2000, $v2 |
| mote check, cache warm | $check_warm | ≤ 300, $v3 |
| build without the cache | $build_none | |
| mote check without the cache | $check_none | |
| mote check, cache cold (writes it) | $check_cold | |

The edit's report: \`$edit_report\`.

EOF
cat "$tmp/section"
if [ "${UPDATE:-0}" = 1 ]; then
	res=$root/bench/cache/results.md
	if [ ! -f "$res" ]; then
		printf '# The build-time gates (docs/cache.md §7)\n\nWritten by `UPDATE=1 sh bench/cache/run.sh`, a section per machine.\n\n' >"$res"
	fi
	awk -v label="## $label" '
		$0 == label { skip = 1; next }
		skip && /^## / { skip = 0 }
		!skip' "$res" >"$tmp/res"
	cat "$tmp/res" "$tmp/section" >"$res"
	echo "run.sh: wrote $res"
fi
exit "$fail"
