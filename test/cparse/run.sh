#!/bin/sh
# The bundled C parser's tests (docs/cparse.md §9): every header under
# test/cparse/ that is a golden case (its first line names the command, as
# a .gyr case's does: `// gyr: cparse -E`), run by test/golden.sh against
# its .expected, and the vendor-header test. Headers in a directory named
# inc/ or under vendor/ are what cases include, not cases. POSIX sh.
#
# usage: test/cparse/run.sh GYR ROOT      (UPDATE=1 rewrites the expectations)

set -u
export LC_ALL=C

[ $# -eq 2 ] || { echo "usage: run.sh GYR ROOT" >&2; exit 2; }
gyr=$1
root=$(cd "$2" && pwd)
min=80

tmp=$(mktemp -d "${TMPDIR:-/tmp}/cparse.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

find "$root/test/cparse" \( -name inc -o -name vendor \) -prune -o -type f -name '*.h' -print | sort >"$tmp/cases"
n=$(wc -l <"$tmp/cases" | tr -d ' ')
fail=0
if [ "$n" -lt "$min" ]; then
	echo "FAIL test/cparse holds $n golden headers, fewer than $min"
	fail=1
fi
# shellcheck disable=SC2046
sh "$root/test/golden.sh" --gyr "$gyr" --root "$root" $(cat "$tmp/cases") || fail=1
sh "$root/test/cparse/vendor/run.sh" "$gyr" || fail=1
exit $fail
