#!/bin/sh
# `mote fmt --check` over the whole tree (docs/tools.md §4): every .mt file
# under std/, bench/, test/, examples/ and drivers/ (those that exist) must
# be formatted. One rule, no list of files: a golden case whose directive
# runs the lexer, the parser or the formatter (its first line is
# `// mote: lex`, `// mote: parse` or `// mote: fmt`) is input text for
# the tool it tests, oddly laid out or broken on purpose, and is left out.
#
#   test/fmt.sh          check; names each file that is not formatted (exit 1)
#   FIX=1 test/fmt.sh    format them in place instead
#
# CI runs it (the job fmt). env: MOTE  the mote binary (default: built
# into build-fmt/ by build.sh).

set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2

if [ -z "${MOTE:-}" ]; then
	OUT="$root/build-fmt" "$root/build.sh" || { echo "fmt.sh: build failed" >&2; exit 2; }
	MOTE=$root/build-fmt/mote
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/fmt.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

dirs=
for d in std bench test examples drivers; do
	[ -d "$d" ] && dirs="$dirs $d"
done
# shellcheck disable=SC2086
find $dirs -name '.*' ! -name . -prune -o -type f -name '*.mt' -print | sort |
while IFS= read -r f; do
	case $(head -n 1 "$f") in
	'// mote: lex'* | '// mote: parse'* | '// mote: fmt'*) ;;
	*) printf '%s\n' "$f" ;;
	esac
done >"$tmp/files"

n=$(wc -l <"$tmp/files" | tr -d ' ')
if [ "${FIX:-0}" = 1 ]; then
	xargs -n 32 "$MOTE" fmt <"$tmp/files"
	status=$?
else
	xargs -n 32 "$MOTE" fmt --check <"$tmp/files" >"$tmp/out"
	status=$?
	cat "$tmp/out"
fi
if [ "$status" -eq 0 ]; then
	echo "fmt.sh: $n files formatted"
else
	echo "fmt.sh: of $n files, the ones above are not formatted (FIX=1 test/fmt.sh formats them)" >&2
	exit 1
fi
