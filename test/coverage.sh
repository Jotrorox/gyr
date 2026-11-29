#!/bin/sh
# Line coverage of src/ under the whole suite, with enforced floors:
#   - at least TOTAL_MIN % over src/ as a whole;
#   - at least FILE_MIN % in every file of src/.
# A file below its floor names itself. The floors are raised, never
# lowered, as the suite grows.
#
# Builds with --coverage into build-cov/ (meson's b_coverage, as
# COVERAGE=1 test/meson.sh sets it up), runs
# test/run.sh, and reads gcov's summary with awk; both ship with the
# compiler, so coverage adds no dependency.
#
# env: GCOV  the gcov to use (default: gcov; for clang builds on Linux,
#            "llvm-cov gcov")

set -u

TOTAL_MIN=90
FILE_MIN=70

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

OUT=$root/build-cov
mkdir -p "$OUT"
find "$OUT" -name '*.gcda' -exec rm -f {} +
COVERAGE=1 OUT=$OUT "$root/test/run.sh" >"$OUT/suite.log" 2>&1
st=$?
if [ "$st" -ne 0 ]; then
	cat "$OUT/suite.log"
	echo "coverage.sh: the suite failed; no coverage measured" >&2
	exit 1
fi

GCOV=${GCOV:-gcov}
# meson names the objects (and their notes and counts) of src/X.c
# TARGET.p/src_X.c.o; gcov is given the counts and names each source as the
# compiler saw it, relative to the build directory
# shellcheck disable=SC2086
(cd "$OUT" && find . -name 'src_*.gcda' -exec $GCOV -n {} + 2>/dev/null) | awk \
	-v total_min="$TOTAL_MIN" -v file_min="$FILE_MIN" -v root="$root/" '
	/^File / {
		f = $2
		gsub(/\047/, "", f)
		if (index(f, root) == 1)
			f = substr(f, length(root) + 1)
		else if (f !~ /^src\//)
			sub(/^.*\/src\//, "src/", f)
		next
	}
	/^Lines executed:/ && f ~ /^src\/.*\.c$/ && !(f in seen) {
		seen[f] = 1
		split($2, a, ":")
		pct = a[2] + 0
		n = $4 + 0
		hit += pct * n / 100
		lines += n
		printf "%-22s %6.2f%% of %5d\n", f, pct, n
		if (pct < file_min) {
			printf "  %s is below its floor of %d%%\n", f, file_min
			bad = 1
		}
		f = ""
	}
	END {
		if (lines == 0) {
			print "coverage.sh: gcov reported nothing (set GCOV?)"
			exit 1
		}
		t = 100 * hit / lines
		printf "%-22s %6.2f%% of %5d\n", "total", t, lines
		if (t < total_min) {
			printf "  src/ as a whole is below its floor of %d%%\n", total_min
			bad = 1
		}
		exit bad
	}'
