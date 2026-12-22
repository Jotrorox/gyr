#!/bin/sh
# lib/sqlite against the system's SQLite: the same statements on a table of
# each size, wall and CPU microseconds per statement.
# usage: sh bench/sqlite/run.sh [GYR] [ROWS...]   (OPS=N: statements a phase)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
gyr=${1:-$here/../../build/gyr}
[ $# -eq 0 ] || shift
[ $# -gt 0 ] || set -- 1000 100000 1000000
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-sqlite-bench.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --release "$here" -o "$tmp/gyr" >/dev/null
"${CC:-cc}" -O2 "$here/ref.c" -lsqlite3 -o "$tmp/ref"
uptime
printf '%8s %-14s %21s %21s\n' rows statement 'gyr wall / cpu us' 'system wall / cpu us'
for rows in "$@"; do
	"$tmp/gyr" "$tmp/a.db" "$rows" "${OPS:-4000}" >"$tmp/a"
	"$tmp/ref" "$tmp/b.db" "$rows" "${OPS:-4000}" >"$tmp/b"
	paste -d ' ' "$tmp/a" "$tmp/b" | awk -v r="$rows" '
		{ printf "%8d %-14s %10.1f %10.1f %10.1f %10.1f\n", r, $1, $2 / 1000, $3 / 1000, $5 / 1000, $6 / 1000 }'
	if command -v sqlite3 >/dev/null 2>&1; then
		sqlite3 -batch -bail "$tmp/a.db" 'PRAGMA integrity_check; SELECT count(*) FROM entries' >"$tmp/check"
		printf 'ok\n%s\n' "$rows" >"$tmp/expected"
		diff -u "$tmp/expected" "$tmp/check"
	fi
	rm -f "$tmp"/?.db*
done
