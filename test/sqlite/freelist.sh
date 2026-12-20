#!/bin/sh
# Run in the suite's private directory. Alternate writers so neither
# engine gets to check only its own freelist and pointer-map layout.
set -eu
driver=$1
cases=0
for size in 512 1024 2048 4096 8192 16384 32768 65536; do
    for vacuum in NONE FULL INCREMENTAL; do
        for mode in DELETE WAL; do
            for creator in gyr native; do
                db="reuse-$size-$vacuum-$mode-$creator.db"
                echo "checking page reuse $size $vacuum $mode $creator"
                setup="PRAGMA page_size=$size; PRAGMA auto_vacuum=$vacuum; PRAGMA journal_mode=$mode;
                    CREATE TABLE items(k INTEGER PRIMARY KEY, label TEXT UNIQUE, payload BLOB);
                    INSERT INTO items VALUES(1,'first',zeroblob($((size*5)))),(2,'second',zeroblob($((size*9)))),(3,'last',x'ABCD');"
                if test "$creator" = native; then
                    sqlite3 -batch -bail "$db" "$setup" >/dev/null
                else
                    "$driver" "$db" "$setup" 'PRAGMA integrity_check' >observed
                    test "$(cat observed)" = ok
                fi
                # Preserve both index entries while freeing the middle
                # record's overflow chain, then reclaim only part of it.
                "$driver" "$db" "DELETE FROM items WHERE k=2; PRAGMA incremental_vacuum(2)" 'PRAGMA freelist_count' >observed
                free=$(cat observed)
                if test "$vacuum" = FULL; then test "$free" = 0; else test "$free" -ge 5; fi
                sqlite3 -batch -bail "$db" "PRAGMA integrity_check; PRAGMA page_size; PRAGMA freelist_count;
                    INSERT INTO items VALUES(4,'new',zeroblob($((size*3)))); DELETE FROM items WHERE k=1;
                    PRAGMA incremental_vacuum(1);" >reference
                tr -d '\r' <reference | sed '/^$/d' >actual
                printf '%s\n' ok "$size" "$free" >expected
                diff -u expected actual
                "$driver" "$db" "BEGIN; UPDATE items SET label=label||k; COMMIT; PRAGMA incremental_vacuum" 'PRAGMA integrity_check' >observed
                test "$(cat observed)" = ok
                sqlite3 -batch -bail "$db" "PRAGMA integrity_check; SELECT label,length(payload) FROM items ORDER BY label;" >reference
                tr -d '\r' <reference >actual
                printf 'ok\nlast3|2\nnew4|%s\n' "$((size*3))" >expected
                diff -u expected actual
                rm -f "$db" "$db-wal" "$db-shm" "$db-gyr-lock"
                cases=$((cases+1))
            done
        done
    done
done
echo "sqlite: $cases alternating writer configurations passed"
