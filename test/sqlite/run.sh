#!/bin/sh
# The example runs without SQLite. Its CLI, if installed, is a separate
# reference implementation for checking both directions of interchange.
set -eu
gyr=$1
root=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-sqlite.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

for host in linux-aarch64 linux-x86_64 macos-aarch64 windows-x86_64; do
    "$gyr" build --locked --host "$host" "$root/examples/sqlite" -o "$tmp/$host.exe"
done

app=$tmp/editor_state
case $(uname -s) in
    MINGW*|MSYS*|CYGWIN*) app=$app.exe ;;
esac
"$gyr" build --locked "$root/examples/sqlite" -o "$app"
cd "$tmp"
"$app" state.db "jo's.gyr" 24 >first
printf "%s\n" "jo's.gyr:24" >expected
diff -u expected first

# A symlink loop forces a lookup error even when the tests run as root.
# Ignoring that error could replace a database with missing transactions.
# Git for Windows can implement ln -s by copying the file.
if ln -s state.db alias.db 2>/dev/null && [ -L alias.db ]; then
    cp state.db before.db
    for sidecar in state.db-wal state.db-shm state.db-journal; do
        ln -s "$sidecar" "$sidecar"
        if "$app" alias.db unintended 99 >/dev/null 2>&1; then
            echo "ignored inaccessible $sidecar" >&2
            exit 1
        fi
        cmp before.db state.db
        rm "$sidecar"
    done
    # A new empty file also needs the sidecar check before its first write.
    : >empty.db
    ln -s empty.db-shm empty.db-shm
    if "$app" empty.db unintended 99 >/dev/null 2>&1; then
        echo "ignored inaccessible empty.db-shm" >&2
        exit 1
    fi
    test ! -s empty.db
    rm empty.db-shm
    "$app" alias.db "jo's.gyr" 24 >/dev/null
    test -L alias.db
fi

# Catch an accidental return to native binding on any target.
for image in "$tmp"/*.exe "$app"; do
    if LC_ALL=C tr '\000' '\n' <"$image" | LC_ALL=C grep -E 'libsqlite3[.]|winsqlite3[.]dll|sqlite3_open_v2' >/dev/null; then
        echo "unexpected SQLite runtime dependency in $image" >&2
        exit 1
    fi
done

if command -v sqlite3 >/dev/null 2>&1; then
    sqlite3 -batch -bail state.db "PRAGMA integrity_check; SELECT line FROM cursors; INSERT INTO cursors VALUES('cli.txt',1024);" >check
    printf 'ok\n24\n' >expected
    tr -d '\r' <check >normalized
    diff -u expected normalized
    "$app" state.db "jo's.gyr" 123 >second
    printf "%s\n" 'cli.txt:1024' "jo's.gyr:123" >expected
    diff -u expected second

    # Run the Gyr writer synchronously while SQLite holds RESERVED.
    case $(uname -s) in
        Darwin|Linux)
            cp state.db before-lock.db
            sqlite3 -batch -bail state.db <<'SQL'
BEGIN IMMEDIATE;
.shell ./editor_state state.db blocked 999 >lock-out 2>lock-error || echo refused >lock-status
ROLLBACK;
SQL
            test -s lock-status
            grep 'database is locked' lock-error >/dev/null
            cmp before-lock.db state.db
            ;;
    esac

    # Start with a file created independently by SQLite. Force both the
    # table and its index to span pages, including an overflow key, negative
    # rowids and a schema larger than the first page. Reopen after writing.
    cat >seed.sql <<'SQL'
PRAGMA page_size=512;
PRAGMA auto_vacuum=NONE;
PRAGMA user_version=42;
PRAGMA application_id=1234;
CREATE TABLE cursors(path TEXT PRIMARY KEY, line INTEGER NOT NULL);
WITH RECURSIVE seq(k) AS (SELECT 0 UNION ALL SELECT k+1 FROM seq WHERE k<499)
INSERT INTO cursors(rowid,path,line)
SELECT k-100,'file '||k||CASE WHEN k=30 THEN hex(zeroblob(4500)) ELSE '' END,k FROM seq;
CREATE TABLE meta(a INTEGER PRIMARY KEY, b, c, UNIQUE(c), UNIQUE(b));
INSERT INTO meta VALUES(-1, X'0000', 2.5), (1, X'FFFF', -3.25);
CREATE INDEX lines ON cursors(line);
CREATE UNIQUE INDEX meta_by_id ON meta(a);
SQL
    i=0
    while [ "$i" -lt 24 ]; do
        printf 'CREATE TABLE history_%s(id INTEGER PRIMARY KEY, full_path TEXT NOT NULL, started INTEGER, modified INTEGER, title TEXT, description TEXT, tags TEXT, revision INTEGER, content BLOB);\n' "$i" >>seed.sql
        i=$((i + 1))
    done
    sqlite3 -batch -bail external.db <seed.sql
    "$app" external.db saved 123 >/dev/null
    "$app" external.db saved 456 >/dev/null
    sqlite3 -batch -bail external.db "PRAGMA integrity_check; PRAGMA user_version; PRAGMA application_id;
        SELECT count(*),sum(line),max(length(path)),min(rowid) FROM cursors;
        SELECT a,hex(b),c FROM meta ORDER BY a;
        SELECT count(*) FROM sqlite_master WHERE type='table';
        SELECT path FROM cursors INDEXED BY lines WHERE line=456 ORDER BY path;
        SELECT count(*) FROM meta INDEXED BY meta_by_id;" >check
    printf '%s\n' ok 42 1234 '501|125206|9007|-100' '-1|0000|2.5' '1|FFFF|-3.25' 26 'file 456' saved 2 >expected
    tr -d '\r' <check >normalized
    diff -u expected normalized

    # Snapshot a live DELETE transaction after forcing a dirty cache spill.
    # No process is using the copy. Both engines must restore the preimage.
    case $(uname -s) in
        Darwin|Linux)
            sqlite3 -batch -bail hot.db <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE records(k INTEGER PRIMARY KEY, message TEXT);
WITH RECURSIVE seq(k) AS (SELECT 1 UNION ALL SELECT k+1 FROM seq WHERE k<130)
INSERT INTO records SELECT k,hex(zeroblob(1100)) FROM seq;
PRAGMA cache_size=12;
PRAGMA cache_spill=1;
PRAGMA synchronous=FULL;
BEGIN IMMEDIATE;
UPDATE records SET message = replace(message, '0', 'z');
.shell cp hot.db recover.db && cp hot.db-journal recover.db-journal
ROLLBACK;
SQL
            if ! cmp -s hot.db recover.db; then
                cp recover.db reference.db
                cp recover.db-journal reference.db-journal
                test "$(sqlite3 -batch -bail reference.db "SELECT count(*) FROM records WHERE message like '0%'")" = 130
                "$app" recover.db saved 123 >/dev/null
                test ! -s recover.db-journal
                sqlite3 -batch -bail recover.db "PRAGMA integrity_check; SELECT count(*) FROM records WHERE message like '0%';" >check
                printf 'ok\n130\n' >expected
                diff -u expected check
            fi
            ;;
    esac

    # Preserve a SQLite-created view when a Gyr transaction changes its source.
    sqlite3 -batch -bail external.db 'CREATE VIEW latest AS SELECT max(line) AS n FROM cursors;'
    "$app" external.db saved 999 >/dev/null
    test "$(sqlite3 -batch -bail external.db 'SELECT n FROM latest' | tr -d '\r')" = 999

    # A primary-key B-tree with a secondary index and overflow records.
    sqlite3 -batch -bail external.db "CREATE TABLE locations(label TEXT UNIQUE, file TEXT COLLATE nocase,line INTEGER,data BLOB,PRIMARY KEY(file,line DESC)) WITHOUT ROWID;
        CREATE INDEX loc_lines ON locations(line, file COLLATE binary);
        WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<100)
        INSERT INTO locations SELECT 'a'||i,'f',i,zeroblob(600) FROM n;"
    "$app" external.db saved 123 >/dev/null
    sqlite3 -batch -bail external.db "PRAGMA integrity_check; SELECT count(*),sum(line),max(length(data)) FROM locations INDEXED BY loc_lines WHERE file='F';" >check
    printf '%s\n' ok '100|5050|600' >expected
    tr -d '\r' <check >normalized
    diff -u expected normalized

    # A database exceeding the supported table width must stay untouched.
    awk 'BEGIN { printf "CREATE TABLE wide(c0"; for(i=1;i<512;i++) printf ",c%d",i; print ");" }' | sqlite3 -batch -bail external.db
    cp external.db original.db
    if "$app" external.db saved 999 >/dev/null 2>&1; then
        echo "accepted an oversized table" >&2
        exit 1
    fi
    cmp original.db external.db
fi

driver=$tmp/interop
workload=$tmp/rift
case $(uname -s) in
    MINGW*|MSYS*|CYGWIN*)
        driver=$driver.exe
        workload=$workload.exe
        "$gyr" build --host windows-x86_64 --locked "$root/test/sqlite/winwal.gyr" -o "$tmp/winwal.exe"
        "$tmp/winwal.exe"
        ;;
esac
"$gyr" build --host native --locked "$root/test/sqlite/interop.gyr" -o "$driver"
echo "checking the Rift schemas, a 20 MiB transaction and an online backup"
"$gyr" build --host native --locked "$root/test/sqlite/rift.gyr" -o "$workload"
cp "$root/test/sqlite/rift.sql" "$root/test/sqlite/rift-queries.sql" .
"$workload" >results
# Reused string comparisons in the migration's CHECK constraints exercise
# the optimizing backend. Give each run its own empty databases.
mkdir optimized
cp rift.sql rift-queries.sql optimized/
"$gyr" build --release --host native --locked "$root/test/sqlite/rift.gyr" -o "$workload"
(cd optimized && "$workload" >results)
diff -u results optimized/results
# IS DISTINCT FROM in the permissions queries needs SQLite 3.39+.
if command -v sqlite3 >/dev/null 2>&1 && sqlite3 :memory: "SELECT 1 IS DISTINCT FROM 2" >/dev/null 2>&1; then
    {
        echo 'PRAGMA foreign_keys=ON; BEGIN EXCLUSIVE;'
        cat rift.sql rift-queries.sql
        echo 'COMMIT;'
    } | sqlite3 -batch -bail -quote :memory: >reference
    # SQLite CLI versions differ on the X prefix in quoted blob fields.
    # Keep the payload and all other result types in the comparison.
    tr -d '\r' <reference | sed -E "s/(^|,)X'([[:xdigit:]]*)'/\1x'\2'/g" >normalized
    diff -u normalized results
    sqlite3 -batch -bail instances.db "PRAGMA integrity_check; PRAGMA user_version;
        SELECT name,node,port,phase,explicitly_stopped,definition FROM instances ORDER BY name;
        SELECT * FROM sequences; SELECT component,version FROM rift_schema;" >observed
    printf '%s\n' ok 2 'games|n2|25566|ready|0|{}' 'hub||25567|creating|0|new' 'lobby||25566|ready|1|{}' 'games|4' 'instances|2' >expected
    tr -d '\r' <observed >normalized
    diff -u expected normalized
    sqlite3 -batch -bail extensions.db "PRAGMA integrity_check; PRAGMA application_id; PRAGMA user_version;
        SELECT namespace,key,hex(value) FROM entries;" >observed
    printf '%s\n' ok 1380533844 1 'lobby|key|00FF' >expected
    tr -d '\r' <observed >normalized
    diff -u expected normalized
    for database in rift.db rift-copy.db; do
        sqlite3 -batch -bail "$database" "PRAGMA integrity_check; PRAGMA foreign_key_check;
            SELECT count(*) FROM sqlite_schema WHERE type='table';
            SELECT count(*),sum(length(entry)) FROM raft_log;
            SELECT time_ms FROM cluster_applied WHERE id=1;" >observed
        printf '%s\n' ok 39 '21|20971522' 2 >expected
        tr -d '\r' <observed >normalized
        diff -u expected normalized
    done
fi
echo "checking that unknown PRAGMAs leave the database unchanged"
"$driver" ignored.db "PRAGMA application_id=4321; CREATE TABLE t(k)" "SELECT 1" >/dev/null
cp ignored.db saved.db
"$driver" ignored.db "PRAGMA unknown_flag=31; PRAGMA main.unknown(-1)" "PRAGMA application_id" >observed
test "$(cat observed)" = 4321
cmp saved.db ignored.db
case $(uname -s) in
    Darwin|Linux)
        sh "$root/test/sqlite/durability.sh" "$gyr" "$root"
        if command -v sqlite3 >/dev/null 2>&1; then
            # Fill a table to the former row limit, let SQLite index it,
            # and cross the limit with a Gyr insert.
            echo "checking 32768-row indexed database interchange"
            setup="CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT);
                WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<8192)
                INSERT INTO t(v) SELECT printf('%07d',i) FROM n;
                INSERT INTO t(v) SELECT v FROM t; INSERT INTO t(v) SELECT v FROM t;"
            report="SELECT count(*),sum(id),max(v) FROM t"
            "$driver" batch.db "$setup" "$report" >observed
            printf '32768|536887296|0008192\n' >expected
            diff -u expected observed
            sqlite3 -batch -bail batch.db "PRAGMA integrity_check; $report;
                DELETE FROM t WHERE id=32768; CREATE INDEX by_value ON t(v)" >observed
            printf 'ok\n32768|536887296|0008192\n' >expected
            diff -u expected observed
            "$driver" batch.db "INSERT INTO t(v) VALUES(NULL)" "PRAGMA integrity_check" >observed
            test "$(cat observed)" = ok
            "$driver" batch.db "INSERT INTO t(v) VALUES('full')" "$report" >observed
            printf '32769|536920065|full\n' >expected
            diff -u expected observed
            sqlite3 -batch -bail batch.db "PRAGMA integrity_check; $report" >observed
            printf 'ok\n32769|536920065|full\n' >expected
            diff -u expected observed

            # A stream larger than both the page cache and the payload
            # pool. Reopen after edits and verify the index in both engines.
            echo "checking 150000 messages with over 128 MiB of payloads"
            sqlite3 -batch -bail messages.db <<'SQL'
PRAGMA auto_vacuum=NONE;
CREATE TABLE messages(id INTEGER PRIMARY KEY, stream TEXT NOT NULL, payload BLOB);
CREATE INDEX by_stream ON messages(stream,id);
WITH RECURSIVE seq(k) AS (VALUES(1) UNION ALL SELECT k+1 FROM seq WHERE k<150000)
INSERT INTO messages SELECT k, CASE WHEN k%2=0 THEN 'a' ELSE 'b' END, zeroblob(920) FROM seq;
SQL
            # Dirty more pages than the cache can retain, then make the
            # savepoint undo log spill too. Only the first update survives.
            "$driver" messages.db "PRAGMA cache_size=64; BEGIN;
                UPDATE messages SET payload=zeroblob(921) WHERE id<=4096;
                SAVEPOINT early;
                UPDATE messages SET payload=zeroblob(950) WHERE id<=4096;
                ROLLBACK TO early; RELEASE early;
                INSERT INTO messages VALUES(150001,'a',X'BABE');
                UPDATE messages SET payload=X'ABCD' WHERE id=65536;
                DELETE FROM messages WHERE id=150000;
                COMMIT" "SELECT count(*) FROM messages" >observed
            test "$(cat observed)" = 150000
            report="SELECT id,length(payload) FROM messages WHERE stream='a' ORDER BY id DESC LIMIT 2"
            "$driver" messages.db "SELECT 1" "$report" >observed
            printf '150001|2\n149998|920\n' >expected
            diff -u expected observed
            sqlite3 -batch -bail messages.db "PRAGMA integrity_check; $report;
                SELECT count(*) FROM messages WHERE id<=4096 AND length(payload)=921;
                SELECT id,hex(payload) FROM messages WHERE id IN (65536,150000,150001) ORDER BY id" >observed
            printf 'ok\n150001|2\n149998|920\n4096\n65536|ABCD\n150001|BABE\n' >expected
            diff -u expected observed
            sh "$root/test/sqlite/fts.sh" "$driver"
            sh "$root/test/sqlite/functions.sh" "$driver"
            sh "$root/test/sqlite/trigger.sh" "$driver"
            setup="CREATE TABLE x(v); INSERT INTO x VALUES(7)"
            while IFS= read -r report; do
                echo "checking $report"
                sqlite3 -batch -bail :memory: "$setup; $report" >expected
                "$driver" :memory: "$setup" "$report" >observed
                diff -u expected observed
            done <"$root/test/sqlite/compound.sql"
        fi
        if test -n "${SQLITE_LOGIC_DIR:-}"; then
            sh "$root/test/sqlite/logic.sh" "$driver" "$SQLITE_LOGIC_DIR"
        fi
        ;;
esac
if command -v sqlite3 >/dev/null 2>&1; then
    case $(uname -s) in
        Darwin|Linux|MINGW*|MSYS*|CYGWIN*) sh "$root/test/sqlite/live.sh" "$root" ;;
    esac
fi
if command -v sqlite3 >/dev/null 2>&1; then
    echo "checking PRAGMA function metadata against SQLite"
    report="SELECT name,builtin,type,enc,narg FROM pragma_function_list WHERE name IN ('count','abs','like','row_number','substr','replace','sum') AND builtin ORDER BY name,narg"
    sqlite3 -batch -bail :memory: "$report" >check
    tr -d '\r' <check >expected
    "$driver" :memory: "SELECT 1" "$report" >observed
    diff -u expected observed
    # Round-trip view triggers created by each implementation. Reopen after
    # the UPDATE and compare the trigger effects and stored definitions.
    echo "checking INSTEAD OF triggers on views"
    schema="CREATE TABLE base(id INTEGER PRIMARY KEY,x TEXT);
        CREATE VIEW api(k,label) AS SELECT id,x FROM base;
        CREATE TRIGGER ins INSTEAD OF INSERT ON api BEGIN INSERT INTO base VALUES(new.k,upper(new.label)); END;
        CREATE TRIGGER upd INSTEAD OF UPDATE OF label ON api BEGIN UPDATE base SET x=new.label WHERE id=old.k; END;
        CREATE TRIGGER del INSTEAD OF DELETE ON api BEGIN DELETE FROM base WHERE id=old.k; END;"
    writes="INSERT INTO api VALUES(12,'apple'),(15,'pear'),(17,'kiwi'); UPDATE api SET label=label||k WHERE k=15; DELETE FROM api WHERE k=12"
    view_report="SELECT k,label FROM api ORDER BY k"
    sqlite3 -batch -bail native-views.db "$schema"
    "$driver" native-views.db "$writes" "$view_report" >observed
    "$driver" gyr-views.db "$schema" "SELECT 1" >/dev/null
    sqlite3 -batch -bail gyr-views.db "$writes; $view_report" >check
    tr -d '\r' <check >expected
    diff -u expected observed
    "$driver" gyr-views.db "SELECT 1" "$view_report" >observed
    diff -u expected observed
    sqlite3 -batch -bail native-views.db "PRAGMA integrity_check; SELECT count(*) FROM sqlite_schema WHERE type='trigger'; $view_report" >check
    printf '%s\n' ok 3 '15|PEAR15' '17|KIWI' >expected
    tr -d '\r' <check >normalized
    diff -u expected normalized
fi
seed="CREATE TABLE docs(id INTEGER PRIMARY KEY, title TEXT UNIQUE);
CREATE TABLE edits(doc INTEGER REFERENCES docs, delta INTEGER);
BEGIN IMMEDIATE;
INSERT INTO docs VALUES(1,'one'),(2,'two'),(3,'three');
INSERT INTO edits VALUES(1,12),(1,-4),(2,9),(2,1);
SAVEPOINT discard; DELETE FROM edits; ROLLBACK TO discard; RELEASE discard;
UPDATE docs SET title=upper(title) WHERE id IN (1,2);
COMMIT;"
report="SELECT d.title, count(e.delta), coalesce(sum(e.delta),0) AS total
 FROM docs d LEFT JOIN edits e ON d.id=e.doc
 GROUP BY d.id ORDER BY total DESC, d.id"
"$driver" edits.db "PRAGMA journal_mode=WAL; $seed" "$report" >actual
test -s edits.db-wal
printf '%s\n' 'TWO|2|10' 'ONE|2|8' 'three|0|0' >expected
diff -u expected actual
if command -v sqlite3 >/dev/null 2>&1; then
    sqlite3 -batch -bail :memory: "$seed $report" >reference
    tr -d '\r' <reference >normalized
    diff -u normalized actual
    sqlite3 -batch -bail edits.db "PRAGMA integrity_check; $report" >check
    printf '%s\n' ok >expected
    cat actual >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized
fi

# A recursive INSERT must persist only its destination table.
fill="CREATE TABLE samples(id INTEGER PRIMARY KEY, v);
WITH RECURSIVE seq(k) AS (SELECT 1 UNION ALL SELECT k+1 FROM seq WHERE k<100)
INSERT INTO samples SELECT k,k*k FROM seq;"
summary="SELECT count(*),sum(v),(SELECT count(*) FROM sqlite_schema) FROM samples"
"$driver" samples.db "$fill" "$summary" >actual
printf '100|338350|1\n' >expected
diff -u expected actual
if command -v sqlite3 >/dev/null 2>&1; then
    sqlite3 -batch -bail :memory: "$fill $summary" >reference
    tr -d '\r' <reference >normalized
    diff -u normalized actual
    sqlite3 -batch -bail samples.db "PRAGMA integrity_check; $summary" >check
    printf '%s\n' ok >expected
    cat actual >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized
fi

# Compare reports and catalog queries with the local reference engine.
# Each runs on an independently initialized database, including the SQL
# which creates the schema. Keep each report on one line.
if command -v sqlite3 >/dev/null 2>&1; then
    setup="CREATE TABLE item(id INTEGER PRIMARY KEY AUTOINCREMENT, category TEXT, n INTEGER, label TEXT UNIQUE) STRICT;
     CREATE TABLE log(item INTEGER REFERENCES item(id) ON DELETE CASCADE);
     CREATE INDEX by_category ON item(category);
     INSERT INTO item(category,n,label) VALUES('a',1,'x'),('b',NULL,'y'),('a',3,'z'),('b',4,'w');
     INSERT INTO log VALUES(1),(1),(NULL),(4);
     CREATE VIEW score(k,total) AS SELECT category,sum(n) FROM item GROUP BY category;
     CREATE VIEW labels AS SELECT label, n FROM item;"
    # SQLite added STRICT tables, DISTINCT FROM and aggregate ORDER BY
    # at different times. Probe the independent CLI before comparing them.
    if ! sqlite3 -batch -bail :memory: "$setup SELECT 1 IS DISTINCT FROM 2,sign(1)" >/dev/null 2>&1; then
        echo 'skipping newer SQL comparisons (old or minimal sqlite3 CLI)'
        exit 0
    fi
    compare_sql() {
        report=$1
        printf 'checking %s\n' "$report"
        "$driver" :memory: "$setup" "$report" >actual
        sqlite3 -batch -bail :memory: "$setup $report" >reference
        tr -d '\r' <reference >normalized
        diff -u normalized actual
    }
    while IFS= read -r report; do
        compare_sql "$report"
    done <<'SQL'
SELECT * FROM score ORDER BY k
SELECT category,sum(n),rank() OVER (ORDER BY sum(n) DESC,category),sum(sum(n)) OVER (ORDER BY category),lag(sum(n),1,-1) OVER (ORDER BY category) FROM item GROUP BY category ORDER BY category
SELECT category,count(*) AS total,sum(count(*)) OVER w FROM item GROUP BY category HAVING total>1 WINDOW w AS (ORDER BY category) ORDER BY category
SELECT id,sum(n) OVER b,rank() OVER a FROM item WINDOW base AS (PARTITION BY category),a AS (base ORDER BY id),b AS (a ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING) ORDER BY id
SELECT id,n-sum(n) OVER (PARTITION BY category),ifnull(lead(n) OVER (ORDER BY id),-1) FROM item ORDER BY row_number() OVER (PARTITION BY category ORDER BY id),id
SELECT i.id,k.total,l.item FROM item i JOIN score k ON k.k=i.category LEFT JOIN log l ON l.item=i.id ORDER BY i.id
SELECT count(*),sum(i.n) FROM item i JOIN item j ON i.category=j.category JOIN log l ON j.id=l.item JOIN labels b ON b.label=i.label
SELECT printf('%06d:%03d %#x %+d %u %r',-12,9,255,1,-1,22),printf('%q %Q %w',NULL,NULL,NULL),printf('%!5.2s','βca'),printf('%#.0f %.0f %e %g',1.125,1.9,1.234,12.3400),format('%!.2f',0.0),format('%n%d',2,3),printf('%.*f',3,1.25),printf('%Q','it''s'),printf('%,d',1000000)
SELECT printf('%.3f %.4f %e %G %.3g',0.00999,0.008999,0.00000123,1234567.89,99.99),printf('%.3c','🎯')
SELECT i.id,(SELECT count(*) FROM log l WHERE l.item=i.id) FROM item i ORDER BY i.id
SELECT id,label FROM item WHERE EXISTS (SELECT 1 FROM log WHERE log.item=item.id) ORDER BY id
SELECT t.category,t.c FROM (SELECT category,count(*) AS c FROM item GROUP BY category) AS t ORDER BY category
SELECT count(*) FILTER (WHERE n>1),sum(n) FILTER (WHERE category='a') FROM item
SELECT date('2024-02-29','+1 day'),strftime('%Y-%m-%d','2024-01-31','start of month','+1 month','-1 day'),time('2024-06-05 13:15:12+02:00')
SELECT 'Foo'='FOO' COLLATE nocase,'abc   '='abc' COLLATE rtrim,'ß'='SS' COLLATE nocase
SELECT i.id,score.total FROM item i JOIN score ON score.k=i.category ORDER BY i.id
SELECT id,id IN (SELECT item FROM log), id NOT IN (SELECT item FROM log) FROM item ORDER BY id
SELECT EXISTS(SELECT * FROM item), NOT EXISTS(SELECT id FROM item WHERE id<0)
SELECT id, n ISNULL, n NOTNULL, n IS DISTINCT FROM 1 FROM item ORDER BY id
SELECT name,seq FROM sqlite_sequence
SELECT id,rank() OVER (ORDER BY n),row_number() OVER (PARTITION BY category ORDER BY id) FROM item ORDER BY id
SELECT id,sum(n) OVER (ORDER BY id ROWS BETWEEN 1 PRECEDING AND CURRENT ROW) FROM item ORDER BY id
PRAGMA table_info(labels)
PRAGMA table_info(sqlite_schema)
PRAGMA table_list(item)
SELECT cid,name,type,pk FROM pragma_table_info('item') ORDER BY cid
SELECT name,origin FROM pragma_index_list('item') ORDER BY name
PRAGMA table_xinfo(item)
PRAGMA index_list(item)
PRAGMA index_info(by_category)
PRAGMA index_xinfo(sqlite_autoindex_item_1)
PRAGMA foreign_key_list(log)
PRAGMA database_list
SELECT quote('abc''xyz'),quote(NULL),quote(x'feff'),quote(123),quote(12.5)
SELECT length(zeroblob(4)), hex(zeroblob(4)), length(randomblob(6)), typeof(random()), hex(char(65,0,66))
SELECT substr('a火b🦉',-3,2), substring('abc',0,2), substr('hello',7,-3), hex(substr(x'ff00fe',-2))
SELECT replace('α🐟β🐟','🐟','!'),instr('α🐟β🐟','β'),instr(x'010203',x'03'), instr('abc','')
SELECT trim('xyabcxyx','xy'),rtrim('🦉 🦉','🦉'),ltrim('ffokff','f'),unicode(char(128293))
SELECT min(2,5,0), max(1,2,3), max(1,NULL), sign('-.3'), sign('xyz'), coalesce(42,abs(-9223372036854775808)), iif(0,abs(-9223372036854775808),1)
SELECT n,typeof(n), n IS NOT DISTINCT FROM 1 FROM item ORDER BY id
SELECT CAST('1.50e2' AS DECIMAL(8,2)), CAST(2 AS VARCHAR(3)), CAST('20' AS INT)='20', CAST(1e40 AS INT), CAST(-1e40 AS INT)
SELECT n,n BETWEEN '2' AND '15' FROM item ORDER BY id
SELECT 'a_1' LIKE 'A!_%' ESCAPE '!', 'βeta' GLOB '[α-γ]*', 'fire🔥' NOT GLOB 'fire?',glob('[^a-c]','d')
SQL
    if sqlite3 -batch :memory: "SELECT json('[]')" >/dev/null 2>&1; then
        compare_sql "SELECT json_array(NULL,'雪',json_object('v',2)),json_extract('[10,20,30]','\$[#-1]'),json_type('[1,true]','\$[1]')"
        compare_sql "SELECT json_set('{}','$.a[0].x',3,'$.a[#]',json_array(4),'$.a[0].x',5),json_remove('[1,2,3]','\$[0]','\$[1]'),json_set('{}','$.a[2]',1),json_remove('{}','$')"
        compare_sql "SELECT key,value,type,atom,fullkey,path FROM json_each('[true,5,null,[1,2]]') ORDER BY key"
        compare_sql "SELECT key,atom,fullkey,path FROM json_tree('[1,true,[null,2]]') WHERE type='integer' ORDER BY id"
        compare_sql "SELECT i.id,(SELECT count(*) FROM json_each(json_array(i.n,i.label)) WHERE value IS NOT NULL) FROM item i ORDER BY i.id"
        compare_sql "SELECT i.id,e.key,e.value FROM item i JOIN json_each(json_array(i.n,i.label)) e ORDER BY i.id,e.key"
        compare_sql "SELECT i.id,e.value FROM item i LEFT JOIN json_tree(json_array(i.n)) e ON e.type='integer' ORDER BY i.id"
        compare_sql "SELECT json_group_array(n),json_group_object(label,n) FROM (SELECT * FROM item ORDER BY id)"
    fi
    if sqlite3 -batch :memory: "SELECT jsonb('[]')" >/dev/null 2>&1; then
        # Some sqlite3 builds accept a digit after a JSON5 zero escape.
        # Check both sides of that boundary against Gyr's contract directly.
        "$driver" :memory: "SELECT 1" \
            "SELECT json_valid('[\"\\0z\"]',2),json_valid('[\"\\01\"]',2)" >actual
        printf '1|0\n' >expected
        diff -u expected actual
        sh "$root/test/sqlite/json.sh" "$driver"
        while IFS= read -r report; do
            compare_sql "$report"
        done <<'SQL'
SELECT json('{foo: 0x10, x: -Infinity, y: .5, z: 2., bar:NaN}'), json_valid('01',2),json_valid('1.',2)
SELECT json('{π' || char(160) || '/*key*/: 7,//line' || char(8232) || '\u0041: "a\' || char(8233) || 'b", y' || char(12288) || ':2}'),json_valid('[-NaN]',2)
SELECT json_valid(x'1531',8),json_valid(x'1631',8),json_valid(x'1431',8),json_valid(x'34307841',8),json_valid(x'35312e35',8),json_valid(x'26312e',8),json_valid(x'263165',8),json_valid(x'162e',8)
SELECT json(x'4b39612262'),json(x'4b39610a62'),hex(jsonb(x'db00021331')),hex(jsonb(x'1bff'))
SELECT json_valid(x'1BFF',4),json_valid(x'1BFF',8),json_valid(x'FF',8),json(x'DB00021331'),json_valid(x'2C1331',8)
SELECT hex(jsonb('{"a":1,"b":[true,null,false]}')),hex(jsonb_array('abc','q',json('[1]'))),hex(jsonb_object('k','A'))
SELECT json(jsonb_set(jsonb_array(1,2),'$[#]',jsonb_object('x',42))),json(jsonb_patch('{a:1,b:2}','{b:null,c:[1]}'))
SELECT json(jsonb_group_array(n)),json(jsonb_group_object(label,n)) FROM (SELECT * FROM item ORDER BY id)
SELECT typeof(jsonb_extract(jsonb('[true,{"a":"雪"}]'),'$[1]')),jsonb_extract(jsonb('[true,{"a":"雪"}]'),'$[1].a')
SQL
        sqlite3 -batch -bail binary.db "CREATE TABLE docs(v BLOB);INSERT INTO docs VALUES(jsonb('{a:[1,2],b:true}'))"
        "$driver" binary.db "UPDATE docs SET v=jsonb_set(v,'$.a[#]',3)" "SELECT json(v) FROM docs" >actual
        sqlite3 -batch -bail binary.db "SELECT json(v) FROM docs WHERE json_valid(v,8)" >reference
        tr -d '\r' <reference >normalized
        diff -u normalized actual
        if sqlite3 -batch :memory: "SELECT * FROM jsonb_tree('[]')" >/dev/null 2>&1; then
            compare_sql "SELECT fullkey,typeof(value),json(value) FROM jsonb_tree('[{},[],[1,2]]') ORDER BY fullkey"
        fi
    fi
    if sqlite3 -batch :memory: "SELECT string_agg(1,',' ORDER BY 1)" >/dev/null 2>&1; then
        compare_sql "SELECT string_agg(label,',' ORDER BY n DESC NULLS LAST),group_concat(DISTINCT category ORDER BY category DESC) FROM item"
    fi
    if sqlite3 -batch :memory: "SELECT 1_000" >/dev/null 2>&1; then
        compare_sql "SELECT 1_234,0xde_ad,-9_223_372_036_854_775_808"
    fi
    if sqlite3 -batch :memory: "SELECT sqrt(4),log(2,8)" >/dev/null 2>&1; then
        compare_sql "SELECT printf('%.5f %.5f %.5f %.5f %.5f',sqrt(2),log(2,8),degrees(atan2(1,0)),mod(-7.5,2),sinh(1)),typeof(floor('3')),sqrt(-1),log(0)"
    fi
    # Compare mutations independently, including persistent schema rewrites.
    modify="CREATE TABLE stock(id INTEGER PRIMARY KEY, label TEXT UNIQUE, n INT, obsolete TEXT);
        CREATE TABLE edits(id INT, delta INT);
        INSERT INTO stock VALUES(1,'oak',2,NULL),(2,'elm',1,NULL),(3,'ash',4,NULL);
        INSERT INTO edits VALUES(1,2),(1,3),(3,-1);
        UPDATE stock SET n=n+d.total FROM (SELECT id,sum(delta) AS total FROM edits GROUP BY id) d WHERE stock.id=d.id;
        UPDATE stock SET (label,n)=(upper(label),n*2) WHERE id!=2;
        ALTER TABLE stock DROP COLUMN obsolete;
        ALTER TABLE stock RENAME COLUMN n TO quantity;
        ALTER TABLE stock RENAME TO inventory;"
    report="SELECT id,label,quantity FROM inventory ORDER BY id"
    "$driver" inventory.db "$modify" "$report" >actual
    sqlite3 -batch -bail :memory: "$modify $report" >reference
    tr -d '\r' <reference >normalized
    diff -u normalized actual
    sqlite3 -batch -bail inventory.db "PRAGMA integrity_check; $report" >check
    printf 'ok\n' >expected
    cat actual >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized

    # Virtual fields occupy no space in table records, even before an
    # INTEGER PRIMARY KEY. An index can contain them or filter by them.
    generated="CREATE TABLE files(tag TEXT AS (lower(path)), id INTEGER PRIMARY KEY, score INT GENERATED ALWAYS AS (base+id) STORED, path TEXT, base INT AS (length(tag)) VIRTUAL NOT NULL, active INT) STRICT;
        CREATE UNIQUE INDEX current_tags ON files(tag) WHERE active=1;
        CREATE INDEX sizes ON files(length(path) DESC,upper(path) COLLATE nocase);
        CREATE UNIQUE INDEX live_names ON files(lower(path),abs(id) DESC) WHERE active=1;
        INSERT INTO files VALUES(NULL,'ABC',1),(8,'Hello',0),(9,'abc',0);
        CREATE TABLE log(k TEXT PRIMARY KEY, score INT AS (v+1), v INT, label TEXT AS (upper(k)) STORED) WITHOUT ROWID;
        CREATE INDEX log_score ON log(score) WHERE score>2;
        CREATE INDEX log_label ON log(lower(label),v DESC);
        INSERT INTO log VALUES('x',7),('z',0);"
    report="SELECT tag,id,score,path,base FROM files WHERE active=1 ORDER BY tag"
    "$driver" generated.db "$generated" "$report" >actual
    sqlite3 -batch -bail generated.db "PRAGMA integrity_check; SELECT tag,id,score,path,base FROM files INDEXED BY current_tags WHERE active=1 ORDER BY tag; UPDATE files SET active=1 WHERE id=8; UPDATE log SET v=4 WHERE k='z';" >check
    printf 'ok\n' >expected
    cat actual >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized
    modify="UPDATE files SET path=path||id; ALTER TABLE files RENAME COLUMN path TO filename; ALTER TABLE files ADD COLUMN total INT AS (score*base) CHECK(total>0); UPDATE log SET v=0 WHERE k='x';"
    report="SELECT tag,id,score,filename,base,total FROM files WHERE active=1 ORDER BY tag"
    "$driver" generated.db "$modify" "$report" >actual
    sqlite3 -batch -bail :memory: "$generated UPDATE files SET active=1 WHERE id=8; $modify $report" >reference
    tr -d '\r' <reference >normalized
    diff -u normalized actual
    sqlite3 -batch -bail generated.db "PRAGMA integrity_check; $report; SELECT * FROM log INDEXED BY log_score WHERE score>2;" >check
    printf 'ok\n' >expected
    cat actual >>expected
    printf 'z|5|4|Z\n' >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized

    # Exercise multiple conflict targets on a native expression index,
    # including a catch-all clause and a schema-level conflict policy.
    conflicts="CREATE TABLE tags(id INTEGER PRIMARY KEY ON CONFLICT IGNORE, label TEXT, score INT NOT NULL ON CONFLICT REPLACE DEFAULT 2, active INT);
        CREATE UNIQUE INDEX active_names ON tags(lower(label)) WHERE active=1;
        INSERT INTO tags VALUES(1,'Oak',NULL,1),(2,'oak',2,0),(3,'Elm',1,1);"
    edit="INSERT INTO tags VALUES(3,'oak',4,1),(2,'Ash',4,1),(5,'Elm',1,0) ON CONFLICT(lower(label)) WHERE active=1 DO UPDATE SET score=score+excluded.score ON CONFLICT DO NOTHING;"
    report="SELECT id,label,score FROM tags WHERE active=1 ORDER BY lower(label)"
    sqlite3 -batch -bail conflicts.db "$conflicts"
    "$driver" conflicts.db "$edit" "$report" >actual
    sqlite3 -batch -bail :memory: "$conflicts $edit $report" >reference
    tr -d '\r' <reference >normalized
    diff -u normalized actual
    sqlite3 -batch -bail conflicts.db "PRAGMA integrity_check; SELECT id,label,score FROM tags INDEXED BY active_names WHERE active=1 ORDER BY lower(label);" >check
    printf 'ok\n' >expected
    cat actual >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized

    composite="CREATE TABLE parent(a TEXT COLLATE NOCASE,b INTEGER,PRIMARY KEY(a,b DESC)) WITHOUT ROWID;
        CREATE TABLE child(x INT,y TEXT,FOREIGN KEY(x,y) REFERENCES parent(b,a) ON UPDATE CASCADE ON DELETE SET NULL);
        INSERT INTO parent VALUES('west',2),('east',5);
        INSERT INTO child VALUES(2,'WEST'),(5,'east'),(NULL,'absent');"
    edit="PRAGMA foreign_keys=ON; ALTER TABLE parent RENAME COLUMN a TO region; UPDATE parent SET (region,b)=('North',7) WHERE b=2; DELETE FROM parent WHERE b=5;"
    report="SELECT rowid,x,y FROM child ORDER BY rowid"
    sqlite3 -batch -bail composite.db "$composite"
    "$driver" composite.db "$edit" "$report" >actual
    sqlite3 -batch -bail :memory: "$composite $edit $report" >reference
    tr -d '\r' <reference >normalized
    diff -u normalized actual
    sqlite3 -batch -bail composite.db "PRAGMA integrity_check; PRAGMA foreign_key_check; $report" >check
    printf 'ok\n' >expected
    cat actual >>expected
    tr -d '\r' <check >normalized
    diff -u expected normalized

    sqlite3 -batch -bail aux.db "CREATE TABLE stock(id INTEGER PRIMARY KEY, qty INTEGER); INSERT INTO stock VALUES(1,10),(2,20);"
    "$driver" main.db "CREATE TABLE edits(id,n); INSERT INTO edits VALUES(1,3),(3,4); ATTACH 'aux.db' AS aux;
        BEGIN; INSERT INTO aux.stock SELECT * FROM main.edits WHERE id>1; COMMIT;" \
        "SELECT e.id,e.n,s.qty FROM main.edits e JOIN aux.stock s ON e.id=s.id ORDER BY e.id" >actual
    printf '1|3|10\n3|4|4\n' >expected
    diff -u expected actual
    sqlite3 -batch -bail aux.db 'PRAGMA integrity_check; SELECT sum(qty) FROM stock' >actual
    printf 'ok\n34\n' >expected
    tr -d '\r' <actual >normalized
    diff -u expected normalized

    # A native ANALYZE adds reserved schema objects. Read them, rebuild
    # stats on a Gyr write, then compare to a fresh independent ANALYZE.
    sqlite3 -batch -bail stats.db "CREATE TABLE s(k TEXT COLLATE NOCASE,v INT);
      CREATE INDEX by_key ON s(k,v DESC); CREATE INDEX positive ON s(v) WHERE v>0;
      CREATE TABLE flags(a,b,PRIMARY KEY(a,b)) WITHOUT ROWID;
      INSERT INTO flags VALUES(1,2),(1,3),(2,2);
      INSERT INTO s VALUES(NULL,1),(NULL,1),('a',2),('A',3),('a',4); ANALYZE;"
    stats="SELECT tbl,idx,stat FROM sqlite_stat1 ORDER BY tbl,idx"
    "$driver" stats.db "INSERT INTO s VALUES('A',2); ANALYZE s" "$stats" >actual
    sqlite3 -batch -bail stats.db "PRAGMA integrity_check; ANALYZE; $stats" >reference
    printf 'ok\n' >expected
    cat actual >>expected
    tr -d '\r' <reference >normalized
    diff -u expected normalized

    geo="CREATE VIRTUAL TABLE geo USING rtree(id,minX,maxX,minY,maxY,+label TEXT,+num INTEGER);"
    if sqlite3 -batch :memory: "$geo SELECT rtreecheck('geo')" >/dev/null 2>&1; then
        "$driver" boxes.db "PRAGMA page_size=512; $geo
            WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<=345)
            INSERT INTO geo SELECT i,i+0.1,i+1.5,-i,0,'hello'||i,i FROM n;" "SELECT count(*),sum(num),rtreecheck('geo') FROM geo" >actual
        sqlite3 -batch -bail boxes.db "SELECT count(*),sum(num),rtreecheck('geo') FROM geo; INSERT INTO geo VALUES(-1,0,1,2,3,'other',5);" >reference
        tr -d '\r' <reference >normalized
        diff -u normalized actual
        "$driver" boxes.db "DELETE FROM geo WHERE id=1" "SELECT count(*),sum(num),rtreecheck('geo') FROM geo" >actual
        sqlite3 -batch -bail boxes.db "PRAGMA integrity_check; SELECT count(*),sum(num),rtreecheck('geo') FROM geo;" >reference
        printf 'ok\n' >expected
        cat actual >>expected
        tr -d '\r' <reference >normalized
        diff -u expected normalized
    fi

    if test "${SQLITE_EXTENDED:-0}" = 1; then
        sh "$root/test/sqlite/freelist.sh" "$driver"
    fi

    # Reuse and truncate free pages in both directions. Check the physical
    # size separately, since some SQLite builds reserve trailer bytes.
    free_sql='PRAGMA page_size=512; PRAGMA auto_vacuum=INCREMENTAL; CREATE TABLE t(x); INSERT INTO t VALUES(zeroblob(62500)); DELETE FROM t;'
    "$driver" free.db "$free_sql" 'PRAGMA freelist_count' >actual
    test "$(cat actual)" = 123
    sqlite3 -batch -bail free.db 'PRAGMA integrity_check; PRAGMA incremental_vacuum(22); PRAGMA page_count; PRAGMA freelist_count' | tr -d '\r' | sed '/^$/d' >actual
    printf '%s\n' ok 104 101 >expected
    diff -u expected actual
    "$driver" free.db 'INSERT INTO t VALUES(zeroblob(1000)); PRAGMA incremental_vacuum' 'PRAGMA page_count' >actual
    test "$(cat actual)" = 5
    sqlite3 -batch -bail free.db 'PRAGMA integrity_check; SELECT length(x) FROM t' | tr -d '\r' >actual
    printf '%s\n' ok 1000 >expected
    diff -u expected actual
    before=$(sqlite3 -batch -bail native-free.db "$free_sql PRAGMA freelist_count" | tr -d '\r')
    "$driver" native-free.db 'PRAGMA incremental_vacuum(22)' 'PRAGMA freelist_count' >actual
    test "$(cat actual)" = "$((before - 22))"
    sqlite3 -batch -bail native-free.db 'PRAGMA integrity_check; PRAGMA incremental_vacuum; PRAGMA page_count' | tr -d '\r' | sed '/^$/d' >actual
    printf '%s\n' ok 3 >expected
    diff -u expected actual

    "$driver" compact.db "$setup PRAGMA page_size=512; PRAGMA auto_vacuum=FULL; VACUUM INTO 'backup.db'; VACUUM; REINDEX by_category;" 'PRAGMA page_size' >actual
    test "$(cat actual)" = 512
    for name in compact.db backup.db; do
        sqlite3 -batch -bail "$name" 'PRAGMA integrity_check; PRAGMA page_size; PRAGMA auto_vacuum; SELECT * FROM score ORDER BY k' >check
        printf '%s\n' ok 512 1 'a|4' 'b|4' >expected
        tr -d '\r' <check >normalized
        diff -u expected normalized
    done
    # Exercise Gyr-created UTF-16 databases with both pointer-map modes.
    for enc in UTF-16le UTF-16be; do
        for av in FULL INCREMENTAL; do
            name="$enc-$av.db"
            "$driver" "$name" "PRAGMA encoding='$enc'; PRAGMA auto_vacuum=$av; $setup" 'SELECT * FROM score ORDER BY k' >actual
            sqlite3 -batch -bail "$name" "PRAGMA integrity_check; PRAGMA encoding; PRAGMA auto_vacuum;
                INSERT INTO item(category,n,label) VALUES('a',5,'🦉'); SELECT id,label FROM item WHERE id=5;" >reference
            mode=1
            if [ "$av" = INCREMENTAL ]; then mode=2; fi
            printf '%s\n' ok "$enc" "$mode" '5|🦉' >expected
            tr -d '\r' <reference >normalized
            diff -u expected normalized
            "$driver" "$name" "INSERT INTO item(category,n,label) VALUES('b',2,'家')" 'SELECT * FROM score ORDER BY k' >actual
            printf '%s\n' 'a|9' 'b|6' >expected
            diff -u expected actual
            test "$(sqlite3 -batch -bail "$name" 'PRAGMA integrity_check' | tr -d '\r')" = ok
        done
    done
fi
