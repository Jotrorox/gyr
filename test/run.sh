#!/bin/sh
# The test suite: unit tests, the comptime reproducibility check, and the
# golden cases (every test/**/*.mt; see test/golden.sh for the directives
# and the // error@LINE: annotations). Exits non-zero if anything fails.
#
#   ./test/run.sh             build into build-sh/ (via build.sh) and run
#   UPDATE=1 ./test/run.sh    rewrite the golden .expected files
#   ./test/run.sh test/roots  golden cases under one path only
#
# env: OUT  build directory (default build-sh); DEBUG=1 and COVERAGE=1
#           are passed on to build.sh, as are CC and CFLAGS.

set -u

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

OUT=${OUT:-$root/build-sh}
case $OUT in /*) ;; *) OUT=$root/$OUT ;; esac
export OUT

TESTS=1 "$root/build.sh" || { echo "run.sh: build failed" >&2; exit 2; }

fail=0
pass=0

run() {
	name=$1
	shift
	if "$@" >"$OUT/$name.log" 2>&1; then
		pass=$((pass + 1))
		echo "ok    $name"
	else
		fail=$((fail + 1))
		echo "FAIL  $name"
		sed 's/^/      /' "$OUT/$name.log"
	fi
}

if [ $# -eq 0 ]; then
	run unit:arena "$OUT/test_arena"
	run unit:intern "$OUT/test_intern"
	run unit:types "$OUT/test_types"
	run unit:lex "$OUT/test_lex" "$root/test/lex/tokens.mt"
	run unit:parse "$OUT/test_parse" "$root/test"
	run unit:resolve "$OUT/test_resolve" "$root/test/resolve"
	run unit:comptime "$OUT/test_comptime" "$root/test/comptime" "$root/std"
	run unit:manifest "$OUT/test_manifest" "$root/test/manifest" "$root/std"
	run unit:ir "$OUT/test_ir" "$root/test/ir"
	run unit:opt "$OUT/test_opt" "$root/test/opt"
	run unit:sim "$OUT/test_sim" "$root/test/sim/isa.txt"
	run ir_corpus sh "$root/test/ir_corpus.sh" "$OUT/mote" "$root"
	run sim_corpus sh "$root/test/sim_corpus.sh" "$OUT/mote" "$root"
	run comptime_repro sh "$root/test/comptime_repro.sh" "$OUT/mote" "$root"
fi

# The golden runner prints one line per failure (or update) and a summary.
sh "$root/test/golden.sh" --mote "$OUT/mote" --root "$root" "$@" >"$OUT/golden.log" 2>&1
status=$?
if [ "$status" -eq 0 ]; then
	pass=$((pass + 1))
	echo "ok    golden: $(tail -n 1 "$OUT/golden.log")"
	grep '^UPDATED' "$OUT/golden.log" | sed 's/^/      /'
else
	fail=$((fail + 1))
	echo "FAIL  golden"
	sed 's/^/      /' "$OUT/golden.log"
fi

echo "run.sh: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
