#!/bin/sh
# Keep native transactions open while the Gyr process reads, writes and
# checkpoints. SQLite runs .shell through cmd.exe on Windows, so use a
# simple executable name there and quote SQL with double quotes.
set -eu
. "$1/test/timeout.sh"
case $(uname -s) in
    MINGW*|MSYS*|CYGWIN*) peer=interop.exe; PATH="$PWD:$PATH"; export PATH ;;
    *) peer=./interop ;;
esac

bounded 90 sqlite3 -batch -bail live.db >native <<SQL || exit $?
PRAGMA page_size=512;
PRAGMA journal_mode=WAL;
PRAGMA wal_autocheckpoint=0;
CREATE TABLE t(id INTEGER PRIMARY KEY,n INTEGER, payload BLOB);
INSERT INTO t VALUES(1,10,NULL);
BEGIN IMMEDIATE;
UPDATE t SET n=90;
.shell $peer live.db "SELECT 1" "SELECT sum(n) FROM t" >read-old
.shell $peer live.db "UPDATE t SET n=80" "SELECT n FROM t" >refused 2>why || echo busy >conflict
COMMIT;
BEGIN;
SELECT n FROM t;
.shell $peer live.db "BEGIN IMMEDIATE; INSERT INTO t VALUES(2,7,zeroblob(2200000)); COMMIT" "SELECT sum(n) FROM t" >gyr-commit
SELECT sum(n) FROM t;
.shell $peer live.db "SELECT 1" "PRAGMA wal_checkpoint(TRUNCATE)" >blocked
COMMIT;
SELECT sum(n),sum(length(payload)) FROM t;
PRAGMA integrity_check;
.shell $peer live.db "SELECT 1" "PRAGMA wal_checkpoint(NOOP)" >before-backfill
.shell $peer live.db "SELECT 1" "PRAGMA wal_checkpoint(FULL)" >backfill
.shell $peer live.db "SELECT 1" "PRAGMA wal_checkpoint(NOOP)" >after-backfill
UPDATE t SET payload=NULL WHERE id=2;
.shell $peer live.db "SELECT 1" "PRAGMA wal_checkpoint(TRUNCATE)" >truncated
.shell $peer live.db "PRAGMA wal_autocheckpoint=1; UPDATE t SET n=n+1" "SELECT sum(n) FROM t" >restart
.shell $peer live.db "SELECT 1" "PRAGMA wal_checkpoint(NOOP)" >automatic
INSERT INTO t VALUES(3,10,NULL);
SELECT sum(n) FROM t;
PRAGMA integrity_check;
SQL
test -s conflict
grep 'database is locked' why >/dev/null
test "$(tr -d '\r' <read-old)" = 10
test "$(tr -d '\r' <gyr-commit)" = 97
grep '^1|' blocked >/dev/null
tr -d '\r' <before-backfill | awk -F '|' 'NR==1 && $1==0 && $2>4062 && $3<$2 { ok=1 } END { exit !ok }'
diff -u backfill after-backfill
tr -d '\r' <backfill | awk -F '|' 'NR==1 && $1==0 && $2>4062 && $3==$2 { ok=1 } END { exit !ok }'
test "$(tr -d '\r' <truncated)" = '0|0|0'
test "$(tr -d '\r' <restart)" = 99
tr -d '\r' <automatic | awk -F '|' 'NR==1 && $1==0 && $2>0 && $3==$2 { ok=1 } END { exit !ok }'
printf '%s\n' wal 0 90 90 '97|2200000' ok 109 ok >expected
tr -d '\r' <native >normalized
diff -u expected normalized
test "$("$peer" live.db 'SELECT 1' 'SELECT sum(n) FROM t')" = 109

# The remaining fixtures use POSIX shell commands inside .shell.
case $(uname -s) in Darwin|Linux) ;; *) exit 0 ;; esac

# Entering WAL mode must honor an existing reader. Leaving it must
# checkpoint even when the new database size exceeds the main file.
bounded 20 sqlite3 -batch -bail modes.db >native <<'SQL' || exit $?
CREATE TABLE t(data);
BEGIN;
SELECT count(*) FROM t;
.shell ./interop modes.db 'PRAGMA journal_mode=WAL' 'PRAGMA journal_mode' >unexpected 2>why-mode || echo busy >mode-conflict
COMMIT;
PRAGMA journal_mode;
SQL
test -s mode-conflict
grep 'database is locked' why-mode >/dev/null
printf '0\ndelete\n' >expected
diff -u expected native
./interop modes.db 'PRAGMA journal_mode=WAL; INSERT INTO t VALUES(zeroblob(54000)); PRAGMA journal_mode=DELETE' 'PRAGMA journal_mode' >final-mode
test "$(cat final-mode)" = delete
sqlite3 -batch -bail modes.db 'PRAGMA integrity_check;SELECT length(data) FROM t' >native
printf 'ok\n54000\n' >expected
diff -u expected native

# Holding a read lock on the last attached file must stop the entire
# group commit. After release both files can change in one transaction.
./interop first.db "ATTACH 'last.db' AS b; BEGIN; CREATE TABLE main.t(v); INSERT INTO main.t VALUES(3); CREATE TABLE b.t(v); INSERT INTO b.t VALUES(4); COMMIT" 'SELECT 1' >/dev/null
cat >update-pair.sh <<'SH'
./interop first.db "ATTACH 'last.db' AS b; BEGIN; UPDATE main.t SET v=10; UPDATE b.t SET v=20; COMMIT" 'SELECT * FROM main.t,b.t'
SH
bounded 20 sqlite3 -batch -bail last.db >native <<'SQL' || exit $?
BEGIN;
SELECT v FROM t;
.shell sh update-pair.sh >unexpected 2>why-pair || echo busy >pair-conflict
COMMIT;
SELECT v FROM t;
SQL
test -s pair-conflict
grep 'database is locked' why-pair >/dev/null
printf '4\n4\n' >expected
diff -u expected native
test "$(sqlite3 -batch -bail first.db 'SELECT v FROM t')" = 3
test "$(sh update-pair.sh)" = '10|20'
sqlite3 -batch -bail first.db "ATTACH 'last.db' AS b; PRAGMA main.integrity_check; PRAGMA b.integrity_check; SELECT * FROM main.t,b.t" >native
printf 'ok\nok\n10|20\n' >expected
diff -u expected native

# The native connection caches table and index roots. Packing tables
# before explicit indexes must invalidate that cache, even on a DML write.
bounded 20 sqlite3 -batch -bail roots.db >native <<'SQL' || exit $?
PRAGMA journal_mode=WAL;
CREATE TABLE a(q);
CREATE INDEX ax ON a(q);
CREATE TABLE b(x);
INSERT INTO b VALUES(1);
SELECT sum(x) FROM b;
.shell ./interop roots.db 'INSERT INTO b VALUES(2)' 'SELECT sum(x) FROM b' >packed
SELECT sum(x) FROM b;
SELECT count(*) FROM a INDEXED BY ax;
PRAGMA integrity_check;
SQL
test "$(cat packed)" = 3
printf '%s\n' wal 1 3 0 ok >expected
diff -u expected native

# A process that died after syncing the WAL but before publishing its
# index left a valid, older SHM header. Copy this state without live locks.
bounded 20 sqlite3 -batch -bail orphan.db >/dev/null <<'SQL' || exit $?
PRAGMA journal_mode=WAL;
CREATE TABLE t(n);
INSERT INTO t VALUES(1);
.shell cp orphan.db-shm restart.db-shm
INSERT INTO t VALUES(2);
.shell cp orphan.db restart.db && cp orphan.db-wal restart.db-wal
SQL
test "$(./interop restart.db 'INSERT INTO t VALUES(3)' 'SELECT sum(n) FROM t')" = 6
sqlite3 -batch -bail restart.db 'PRAGMA integrity_check;SELECT sum(n) FROM t' >after
printf 'ok\n6\n' >expected
diff -u expected after

# A reader of two live WAL files keeps both snapshots across the Gyr
# commit. After release both SQLite indexes must expose the new rows.
bounded 20 sqlite3 -batch -bail first.db >native <<'SQL' || exit $?
ATTACH 'last.db' AS b;
PRAGMA main.journal_mode=WAL;
PRAGMA b.journal_mode=WAL;
BEGIN;
SELECT * FROM main.t,b.t;
.shell ./interop first.db "ATTACH 'last.db' AS b; BEGIN; UPDATE main.t SET v=11; UPDATE b.t SET v=21; COMMIT" "SELECT * FROM main.t,b.t" >pair-written
SELECT * FROM main.t,b.t;
COMMIT;
SELECT * FROM main.t,b.t;
PRAGMA main.integrity_check;
PRAGMA b.integrity_check;
SQL
test "$(cat pair-written)" = '11|21'
printf '%s\n' wal wal '10|20' '10|20' '11|21' ok ok >expected
diff -u expected native
