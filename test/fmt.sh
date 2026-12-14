#!/bin/sh
# `gyr fmt --check` over the whole tree (docs/tools.md §4): every .gyr file
# under std/, lib/, libs/, bench/, test/, examples/ and drivers/ (those that exist) must
# be formatted. One rule, no list of files: a golden case whose directive
# runs the lexer, the parser or the formatter (its first line is
# `// gyr: lex`, `// gyr: parse` or `// gyr: fmt`) is input text for
# the tool it tests, oddly laid out or broken on purpose, and is left out.
#
#   test/fmt.sh          check; names each file that is not formatted (exit 1)
#   FIX=1 test/fmt.sh    format them in place instead
#
# CI runs it (the job fmt). env: GYR  the gyr binary (default: built
# into build-fmt/ by meson).

set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2

if [ -z "${GYR:-}" ]; then
	. "$root/test/meson.sh"
	meson_build "$root/build-fmt" || { echo "fmt.sh: build failed" >&2; exit 2; }
	GYR=$root/build-fmt/gyr
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/fmt.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

dirs=
for d in std lib libs bench test examples drivers; do
	[ -d "$d" ] && dirs="$dirs $d"
done
# shellcheck disable=SC2086
find $dirs -name '.*' ! -name . -prune -o -type f -name '*.gyr' -print | sort |
while IFS= read -r f; do
	case $(head -n 1 "$f") in
	'// gyr: lex'* | '// gyr: parse'* | '// gyr: fmt'*) ;;
	*) printf '%s\n' "$f" ;;
	esac
done >"$tmp/files"

n=$(wc -l <"$tmp/files" | tr -d ' ')
if [ "${FIX:-0}" = 1 ]; then
	xargs -n 32 "$GYR" fmt <"$tmp/files"
	status=$?
else
	xargs -n 32 "$GYR" fmt --check <"$tmp/files" >"$tmp/out"
	status=$?
	cat "$tmp/out"
fi
if [ "$status" -eq 0 ]; then
	echo "fmt.sh: $n files formatted"
else
	echo "fmt.sh: of $n files, the ones above are not formatted (FIX=1 test/fmt.sh formats them)" >&2
	exit 1
fi
