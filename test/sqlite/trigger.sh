#!/bin/sh
# Compare connection-local triggers against an independently initialized
# SQLite database. Run inside the isolated directory owned by run.sh.
set -eu
driver=$1
setup="CREATE TABLE item(k INTEGER PRIMARY KEY, n INTEGER);
ATTACH ':memory:' AS aux;
CREATE TABLE aux.log(k INTEGER PRIMARY KEY, delta);
CREATE TEMP TABLE trace(i INTEGER PRIMARY KEY, n);
CREATE TEMP TRIGGER mirror AFTER INSERT ON main.item
BEGIN
    INSERT INTO log VALUES(new.k, new.n);
    INSERT INTO trace(n) SELECT sum(delta) FROM aux.log;
END;
CREATE TEMP TRIGGER adjust AFTER UPDATE OF n ON main.item WHEN new.n!=old.n
BEGIN UPDATE log SET delta=new.n WHERE k=new.k; END;
CREATE TEMP TRIGGER gone AFTER DELETE ON main.item
BEGIN DELETE FROM log WHERE k=old.k; END;
CREATE TEMP TRIGGER record AFTER UPDATE ON aux.log
BEGIN INSERT INTO trace(n) VALUES(new.delta-old.delta); END;
INSERT INTO item VALUES(1,2),(2,5),(3,7);
BEGIN;
UPDATE item SET n=10 WHERE k=2;
SAVEPOINT after_update;
DELETE FROM item WHERE k=1;
ROLLBACK TO after_update;
RELEASE after_update;
DELETE FROM item WHERE k=3;
COMMIT;"
for report in \
    "SELECT * FROM item ORDER BY k" \
    "SELECT * FROM aux.log ORDER BY k" \
    "SELECT * FROM temp.trace ORDER BY i" \
    "SELECT changes(),total_changes(),last_insert_rowid()" \
    "SELECT name,tbl_name FROM temp.sqlite_schema WHERE type='trigger' ORDER BY name"
do
    echo "checking TEMP trigger $report"
    printf '%s\n%s;\n' "$setup" "$report" | sqlite3 -batch -bail :memory: >expected
    "$driver" :memory: "$setup" "$report" >observed
    diff -u expected observed
done

# URI query and fragment delimiters must not be interpreted when escaped.
url='file:uri%20path%23%3F%25+db?mode=rwc&cache=private#ignored'
echo "checking file URI interchange"
"$driver" "$url" 'CREATE TABLE entry(v); INSERT INTO entry VALUES(42)' 'SELECT v FROM entry' >observed
test "$(cat observed)" = 42
test -f 'uri path#?%+db'
sqlite3 -batch -bail 'uri path#?%+db' "INSERT INTO entry VALUES(43); PRAGMA integrity_check" >observed
test "$(cat observed)" = ok
"$driver" :memory: "ATTACH 'file:uri%20path%23%3F%25+db?mode=ro' AS u" 'SELECT sum(v) FROM u.entry' >observed
test "$(cat observed)" = 85

# Some native builds omit the deprecated default_cache_size pragma.
if test "$(sqlite3 -batch -bail :memory: 'PRAGMA default_cache_size=123; PRAGMA default_cache_size')" = 123; then
    echo "checking persistent cache size across writers"
    sqlite3 -batch -bail cache.db 'PRAGMA default_cache_size=321; CREATE TABLE settings(q)'
    test "$("$driver" cache.db 'INSERT INTO settings VALUES(1)' 'PRAGMA default_cache_size')" = 321
    test "$(sqlite3 -batch -bail cache.db 'PRAGMA default_cache_size')" = 321
    test "$("$driver" cache.db 'PRAGMA default_cache_size=-777' 'PRAGMA cache_size')" = 777
    test "$(sqlite3 -batch -bail cache.db 'PRAGMA default_cache_size')" = 777
fi

echo "checking WAL export and backup over an existing native file"
sqlite3 -batch -bail source.db "PRAGMA page_size=1024; PRAGMA encoding='UTF-16le'; CREATE TABLE names(k INTEGER PRIMARY KEY, label TEXT UNIQUE, b BLOB); INSERT INTO names VALUES(1,'ä',zeroblob(6100)); CREATE VIEW lengths AS SELECT k,label,length(b) AS n FROM names; PRAGMA user_version=271;"
sqlite3 -batch -bail destination.db "PRAGMA page_size=4096; CREATE TABLE old(x); INSERT INTO old VALUES(1)"
"$driver" source.db "PRAGMA journal_mode=WAL; INSERT INTO names VALUES(2,'π',zeroblob(3245))" 'SELECT count(*) FROM names' destination.db >observed
test "$(cat observed)" = 2
printf '%s\n' ok 1024 271 '1|ä|6100' '2|π|3245' >expected
for copy in snapshot.db destination.db; do
    sqlite3 -batch -bail "$copy" "PRAGMA integrity_check; PRAGMA page_size; PRAGMA user_version; SELECT * FROM lengths ORDER BY k" >observed
    diff -u expected observed
done
