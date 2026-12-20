#!/bin/sh
# Differential runner for the five integer/text SELECT corpora in
# sqllogictest. Supply an absolute path to the checkout's test directory.
# Run inside the isolation directory created by test/sqlite/run.sh.
set -eu
driver=$1
corpus=$2
export LC_ALL=C
export GYR_LOGIC_NULL=1
command -v sqlite3 >/dev/null 2>&1 || { echo "SQLITE_LOGIC_DIR requires the sqlite3 CLI" >&2; exit 1; }
for suite in select1 select2 select3 select4 select5; do
    # Flatten the multiline records and group consecutive setup statements.
    # Run the SQL independently on both engines, including any DDL between
    # query groups. Compare actual values without relying on stored hashes.
    awk '
    BEGIN { RS=""; FS="\n"; batch="" }
    function flush() { if (batch!="") print "setup BEGIN;" batch "COMMIT;"; batch="" }
    /^hash-threshold / { next }
    /^statement ok/ { for(i=2;i<=NF;i++) batch=batch $i " "; batch=batch ";"; next }
    /^query [IT]+ (nosort|rowsort|valuesort)/ {
        flush()
        split($1,header," ")
        printf "%s", header[3]
        for(i=2;i<=NF && $i!="----";i++) printf " %s", $i
        print ""
        next
    }
    { print "unexpected record: " $1 >"/dev/stderr"; exit 1 }
    END { flush() }' "$corpus/$suite.test" >records
    # An empty or partial download must not produce a successful comparison.
    case "$suite" in
        select1|select2) expected=1000 ;;
        select3) expected=3320 ;;
        select4) expected=2832 ;;
        select5) expected=732 ;;
    esac
    count=$(awk '$1!="setup" {n++} END {print n+0}' records)
    if test "$count" != "$expected"; then
        echo "$suite contains $count queries, expected $expected" >&2
        exit 1
    fi
    n=0
    : >oracle.sql
    while read -r mode sql; do
        if test "$mode" = setup; then
            printf '%s\n' "$sql" >>oracle.sql
            "$driver" "$suite.db" "$sql" 'SELECT 1' >/dev/null
        else
            n=$((n+1))
            printf '.print @%s %s\n%s;\n' "$n" "$mode" "$sql" >>oracle.sql
            printf '@%s %s\n' "$n" "$mode"
            "$driver" "$suite.db" 'SELECT 1' "$sql" || { echo "$suite query $n failed: $sql" >&2; exit 1; }
        fi
    done <records >actual.logic
    sqlite3 -batch -bail -nullvalue NULL :memory: <oracle.sql >native.logic
    for engine in native actual; do
        awk -F '[|]' '
        /^@/ { split($0,h," "); id=h[1]; mode=h[2]; k=0; print id; next }
        mode=="valuesort" { for(i=1;i<=NF;i++) print id, $i; next }
        mode=="rowsort" { print id, $0; next }
        { print id, ++k, $0 }' "$engine.logic" >unsorted
        sort unsorted >"$engine.sorted"
    done
    diff -u native.sorted actual.sorted
    echo "$suite: $n queries matched SQLite"
done
