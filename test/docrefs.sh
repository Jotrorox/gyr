#!/bin/sh
# User-visible strings must not cite a docs/*.md file that does not exist.
# Scans the string literals (not the comments) of src/ and tools/ for
# docs/NAME.md and fails for every NAME with no file under docs/.
#
#   test/docrefs.sh

set -u

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

bad=$(find src tools -type f \( -name '*.c' -o -name '*.h' \) | sort | xargs awk '
{
	line = $0
	while (match(line, /docs\/[A-Za-z0-9_]+\.md/)) {
		pre = substr($0, 1, length($0) - length(line) + RSTART - 1)
		name = substr(line, RSTART, RLENGTH)
		line = substr(line, RSTART + RLENGTH)
		gsub(/\\./, "", pre)
		if (pre ~ /^[ \t]*(\*|\/\*|\/\/)/) continue
		n = gsub(/"/, "\"", pre)
		if (n % 2 == 0) continue
		if (pre ~ /(\/\*|\/\/)[^"]*$/ && pre !~ /"[^"]*"[^"]*$/) continue
		print FILENAME ":" FNR ": " name
	}
}' | while IFS= read -r l; do
	f=${l##* }
	[ -f "$f" ] || echo "$l"
done)

if [ -n "$bad" ]; then
	echo "docrefs: a user-visible string cites a missing doc:" >&2
	echo "$bad" >&2
	exit 1
fi
echo "docrefs: ok"
