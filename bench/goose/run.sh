#!/bin/sh
# Goose's sixteen benchmarks ported to Mote (Phase 4 task 71,
# bench/goose/results.md, docs/host.md §15).
#
#   sh bench/goose/run.sh MOTE ROOT            check: every port at its small
#                                              size, built and run natively,
#                                              its lines against Goose's in
#                                              expected/NAME.small
#   sh bench/goose/run.sh MOTE ROOT compare    both sides built and run natively
#                                              on this machine, now: the table
#
# Each port has its size on a `// BENCH_N` line; as Goose's run_bench.py
# does, the line is rewritten in a copy (under $TMPDIR, beside a copy of
# mote.toml) for another size. check runs on a host that is this
# machine (macOS on Apple silicon, Linux on AArch64 or x86-64) and skips with a line
# elsewhere; ./test/run.sh runs it.
#
# compare needs Goose's compiler built from its source with this machine's
# clang (GOOSE=…/build/goose, GOOSE_BENCH=…/goose/bench/goose: its .goose
# files) and skips with a line without it. SIZE (small, medium, large;
# default large) picks the size, ONLY="sum tree" some benchmarks, REPS the
# timed runs (default 3, after 2 warm-ups: Goose's policy, best of the
# runs). Both sides are timed as whole processes by wall.c, as Goose's
# results are; their output must equal expected/NAME.SIZE (small, large) or
# each other (medium). It prints a row per benchmark, Mote's and Goose's
# ms and their ratio (Mote / Goose: above 1 Mote is slower), and the
# geometric mean of the ratios.
#
# The benchmarks that need threads (threads.txt, task 76: Goose's threaded
# Mandelbrot sample) run in both modes too: check at the small size against
# Goose's lines (stdout; the times go to stderr), compare as a row of its
# own after the geometric mean, which stays the sixteen's. Goose's file is
# the sample under $GOOSE_BENCH/../.., its MAXITER line rewritten.
set -u

mote=$1
root=$2
mode=${3:-check}
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
case $root in /*) ;; *) root=$(pwd)/$root ;; esac
here=$root/bench/goose
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-goose.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

host=
case "$(uname -s) $(uname -m)" in
"Darwin arm64") host=macos-aarch64 ;;
"Linux aarch64") host=linux-aarch64 ;;
"Linux x86_64") host=linux-x86_64 ;;
esac
if [ -z "$host" ]; then
	echo "goose: skipped: this machine is no host Mote builds for (the ports run natively)"
	exit 0
fi

# sized NAME N OUT.mt: the port with its BENCH_N line set to N
sized() {
	sed -E "s|^(const [A-Za-z_0-9]+: [a-z0-9]+ = )[0-9]+( // BENCH_N)$|\\1$2\\2|" \
		"$here/$1.mt" >"$3"
	grep -q "= $2 // BENCH_N" "$3"
}

# the sizes: NAME FILE SMALL MEDIUM LARGE
list=$(grep -v '^#' "$here/sizes.txt")
threaded=$(grep -v '^#' "$here/threads.txt")

fail=0
if [ "$mode" = check ]; then
	cp "$here/mote.toml" "$tmp/mote.toml"
	n=0
	{ echo "$list"; echo "$threaded"; } | {
		while read -r name file small medium large; do
			n=$((n + 1))
			if ! sized "$name" "$small" "$tmp/$name.mt"; then
				echo "FAIL goose: $name has no BENCH_N line"
				fail=$((fail + 1))
				continue
			fi
			if ! (cd "$tmp" && "$mote" build --host "$host" "$name.mt" -o "$name") >"$tmp/build.log" 2>&1; then
				echo "FAIL goose: $name does not build"
				sed 's/^/  /' "$tmp/build.log"
				fail=$((fail + 1))
				continue
			fi
			if echo "$threaded" | grep -q "^$name "; then
				"$tmp/$name" >"$tmp/$name.out" 2>/dev/null   # its times on stderr
			else
				"$tmp/$name" >"$tmp/$name.out" 2>&1
			fi
			if ! cmp -s "$here/expected/$name.small" "$tmp/$name.out"; then
				echo "FAIL goose: $name at N = $small differs from Goose's lines"
				diff -u "$here/expected/$name.small" "$tmp/$name.out" | sed '1,2d; s/^/  /'
				fail=$((fail + 1))
			fi
		done
		echo "goose: $n ports at their small size on $host, $fail differ"
		[ "$fail" -eq 0 ]
	}
	st=$?
	# Windows (docs/windows.md §8): the same ports through the runner
	# MOTE_WINDOWS names, mote run building and running each
	if [ -n "${MOTE_WINDOWS:-}" ]; then
		{ echo "$list"; echo "$threaded"; } | {
			n=0
			while read -r name file small medium large; do
				n=$((n + 1))
				sized "$name" "$small" "$tmp/$name.mt" || continue
				if echo "$threaded" | grep -q "^$name "; then
					(cd "$tmp" && "$mote" run --host windows-x86_64 --until 300s "$name.mt") \
						</dev/null >"$tmp/$name.win" 2>/dev/null
				else
					(cd "$tmp" && "$mote" run --host windows-x86_64 --until 300s "$name.mt") \
						</dev/null >"$tmp/$name.win" 2>&1
				fi
				if ! cmp -s "$here/expected/$name.small" "$tmp/$name.win"; then
					echo "FAIL goose: $name at N = $small on windows-x86_64 differs from Goose's lines"
					diff -u "$here/expected/$name.small" "$tmp/$name.win" | sed '1,2d; s/^/  /'
					fail=$((fail + 1))
				fi
			done
			echo "goose: $n ports at their small size on windows-x86_64, $fail differ"
			[ "$fail" -eq 0 ]
		} || st=1
	else
		echo "goose: windows-x86_64 skipped: MOTE_WINDOWS names no Windows machine (docs/windows.md §6)"
	fi
	exit $st
fi

if [ "$mode" != compare ]; then
	echo "usage: sh bench/goose/run.sh MOTE ROOT [check|compare]" >&2
	exit 2
fi
if [ -z "${GOOSE:-}" ] || [ ! -x "${GOOSE:-}" ] || [ ! -d "${GOOSE_BENCH:-}" ]; then
	echo "goose: compare skipped: GOOSE (its compiler, built from source) and GOOSE_BENCH (its bench/goose) are not set"
	exit 0
fi
cc=${CC:-clang}
size=${SIZE:-large}
reps=${REPS:-3}
case $size in small) col=3 ;; medium) col=4 ;; large) col=5 ;; *) echo "SIZE is small, medium or large" >&2; exit 2 ;; esac
"$cc" -std=c11 -O2 -o "$tmp/wall" "$here/wall.c" || exit 1
cp "$here/mote.toml" "$tmp/mote.toml"
cp "$GOOSE_BENCH/rng.goose" "$tmp/rng.goose"
echo "goose: $size size on $host; Goose $("$GOOSE" --version 2>/dev/null | head -1), $("$cc" --version | head -1)"
printf '%-10s %12s %12s %8s\n' benchmark "Mote ms" "Goose ms" ratio
status=0
echo "$list" | {
	logsum=0
	k=0
	while read -r name file small medium large; do
		if [ -n "${ONLY:-}" ] && ! echo " $ONLY " | grep -q " $name "; then
			continue
		fi
		n=$(echo "$name $file $small $medium $large" | cut -d' ' -f$col)
		sized "$name" "$n" "$tmp/$name.mt" || { echo "FAIL goose: $name has no BENCH_N line"; fail=$((fail + 1)); continue; }
		base=${file%.goose}
		sed -E "s/^([[:space:]]*let[[:space:]]+[A-Za-z_0-9]+[[:space:]]*=[[:space:]]*)[0-9]+([[:space:]]*;.*BENCH_N.*)$/\\1$n\\2/" \
			"$GOOSE_BENCH/$file" >"$tmp/g_$base.goose"
		if ! (cd "$tmp" && "$mote" build --host "$host" "$name.mt" -o "m_$name") >"$tmp/build.log" 2>&1; then
			echo "FAIL goose: $name: Mote does not build"; sed 's/^/  /' "$tmp/build.log"; fail=$((fail + 1)); continue
		fi
		if ! (cd "$tmp" && "$GOOSE" -O2 --standalone -o "g_$base.c" "g_$base.goose" &&
			"$cc" -O2 -DGS_STACK_RESERVE=2147483648ull "g_$base.c" -o "g_$name" -pthread -lm) >"$tmp/build.log" 2>&1; then
			echo "FAIL goose: $name: Goose does not build"; sed 's/^/  /' "$tmp/build.log"; fail=$((fail + 1)); continue
		fi
		mt=$("$tmp/wall" 2 "$reps" "$tmp/m.out" "$tmp/m_$name" | cut -d' ' -f1)
		gt=$("$tmp/wall" 2 "$reps" "$tmp/g.out" "$tmp/g_$name" | cut -d' ' -f1)
		if [ -z "$mt" ] || [ -z "$gt" ]; then
			echo "FAIL goose: $name: a run failed"; fail=$((fail + 1)); continue
		fi
		ref=$here/expected/$name.$size
		[ -f "$ref" ] || ref=$tmp/g.out
		if ! cmp -s "$ref" "$tmp/m.out" || ! cmp -s "$ref" "$tmp/g.out"; then
			echo "FAIL goose: $name: the outputs differ"; fail=$((fail + 1)); continue
		fi
		ratio=$(awk -v m="$mt" -v g="$gt" 'BEGIN { printf "%.2f", m / g }')
		logsum=$(awk -v s="$logsum" -v m="$mt" -v g="$gt" 'BEGIN { printf "%.9f", s + log(m / g) }')
		k=$((k + 1))
		printf '%-10s %12.1f %12.1f %8s\n' "$name" "$mt" "$gt" "$ratio"
	done
	if [ "$k" -gt 0 ]; then
		awk -v s="$logsum" -v k="$k" 'BEGIN { printf "geomean    %34.2f  (%d benchmarks)\n", exp(s / k), k }'
	fi
	[ "$fail" -eq 0 ]
} || status=1

# the benchmarks that need threads: a row each, outside the geometric mean
goose_root=$GOOSE_BENCH/../..
echo "$threaded" | {
	while read -r name file small medium large; do
		if [ -n "${ONLY:-}" ] && ! echo " $ONLY " | grep -q " $name "; then
			continue
		fi
		n=$(echo "$name $file $small $medium $large" | cut -d' ' -f$col)
		sized "$name" "$n" "$tmp/$name.mt" || { echo "FAIL goose: $name has no BENCH_N line"; exit 1; }
		sed -E "s/^let MAXITER = [0-9]+;/let MAXITER = $n;/" "$goose_root/$file" >"$tmp/g_$name.goose"
		if ! (cd "$tmp" && "$mote" build --host "$host" "$name.mt" -o "m_$name") >"$tmp/build.log" 2>&1; then
			echo "FAIL goose: $name: Mote does not build"; sed 's/^/  /' "$tmp/build.log"; exit 1
		fi
		if ! (cd "$tmp" && "$GOOSE" -O2 --standalone -o "g_$name.c" "g_$name.goose" &&
			"$cc" -O2 -DGS_STACK_RESERVE=2147483648ull "g_$name.c" -o "g_$name" -pthread -lm) >"$tmp/build.log" 2>&1; then
			echo "FAIL goose: $name: Goose does not build"; sed 's/^/  /' "$tmp/build.log"; exit 1
		fi
		mt=$("$tmp/wall" 2 "$reps" "$tmp/m.out" "$tmp/m_$name" 2>"$tmp/m.err" | cut -d' ' -f1)
		gt=$("$tmp/wall" 2 "$reps" "$tmp/g.out" "$tmp/g_$name" 2>"$tmp/g.err" | cut -d' ' -f1)
		ref=$here/expected/$name.$size
		[ -f "$ref" ] || ref=$tmp/g.out
		if [ -z "$mt" ] || [ -z "$gt" ] || ! cmp -s "$ref" "$tmp/m.out" || ! cmp -s "$ref" "$tmp/g.out"; then
			echo "FAIL goose: $name: a run failed or the outputs differ"; exit 1
		fi
		printf '%-10s %12.1f %12.1f %8s  (threads; last runs: Mote %s, Goose %s)\n' "$name" "$mt" "$gt" \
			"$(awk -v m="$mt" -v g="$gt" 'BEGIN { printf "%.2f", m / g }')" \
			"$(tail -1 "$tmp/m.err")" "$(tail -1 "$tmp/g.err")"
	done
} || status=1
exit $status
