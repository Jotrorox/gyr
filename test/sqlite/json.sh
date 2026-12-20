#!/bin/sh
# Exercise every one-byte header and every combination of tag and
# single-byte payload. Flags 4 and 8 test different validation paths.
# Run in the private working directory provided by run.sh.
set -eu
driver=$1
extended=${SQLITE_EXTENDED:-0}
expected_rows=4352
if test "$extended" = 1; then expected_rows=65792; fi
echo "checking JSONB headers and payloads against native SQLite"
awk -v extended="$extended" '
function record(hex) {
    if (n == 0) printf "WITH samples(i,v) AS (VALUES "
    if (n != 0) printf ","
    printf "(%d,x%c%s%c)", n, 39, hex, 39
    if (++n == 256) {
        print ") SELECT hex(v), json_valid(v,4), json_valid(v,8) FROM samples ORDER BY i"
        n = 0
    }
}
BEGIN {
    for (i = 0; i < 256; i++) record(sprintf("%02x", i))
    for (header = 0; header < 256; header++) {
        if (extended != 1 && (header < 16 || header >= 32)) continue
        for (i = 0; i < 256; i++) record(sprintf("%02x%02x", header, i))
    }
    if (n != 0) exit 1
}' >jsonb.sql
: >observed
while IFS= read -r report; do
    "$driver" :memory: "SELECT 1" "$report" >>observed
done <jsonb.sql
sed 's/$/;/' jsonb.sql | sqlite3 -batch -bail :memory: >expected
test "$(wc -l <expected)" -eq "$expected_rows"
diff -u expected observed
