#!/bin/sh
# The real package has no crash switches. Build a disposable copy with
# deterministic process exits around its actual write and sync operations.
# Run from the caller's mktemp directory with the unmodified interop driver.
set -eu
gyr=$1
root=$2
mkdir faults
cp -R "$root/lib/sqlite/src" faults/src
cp "$root/lib/sqlite/gyr.toml" faults/
mkdir crash
cp "$root/test/sqlite/interop.gyr" crash/main.gyr
cat >crash/gyr.toml <<'TOML'
[project]
name = "sqlite_crash"
[deps]
sqlite = { path = "../faults" }
TOML
cat >faults/src/fault.gyr <<'GYR'
use hal.host
use hal.host.Fd
use os.env
use os.sys
use std.str

fn page_faults() -> bool {
    var name: [u8; 64] = [0; 64]
    return env.get("PAGE_FAULTS", &mut name).is_some()
}

fn interrupt_at(point: &[u8]) {
    var name: [u8; 64] = [0; 64]
    if let Some(n) = env.get("INTERRUPT_AT", &mut name) {
        if str.eq(point, &name[0..n]) { host.exit(81) }
    }
}

fn interrupt_write(fd: &Fd, buf: &[u8]) -> Result<(), Error> {
    var value: [u8; 64] = [0; 64]
    // Model volatile writes disappearing at power loss before fsync.
    // Select a reproducible mixture of old, new and torn sectors. Visit
    // in reverse order so a persisted file extension can leave holes.
    if let Some(n) = env.get("SECTOR_SEED", &mut value) {
        var state = str.parse_u32(&value[0..n]).unwrap()
        let size: usize = if state % 2 == 0 { 512 } else { 4096 }
        for i in (0..(buf.len() + size - 1) / size).rev() {
            state = state *% 1664525 +% 1013904223
            let at = i * size
            let len = size.min(buf.len() - at)
            let cut = state as usize % len
            let mode = state >> 30
            if mode == 0 { continue }
            let start = if mode == 1 { at + cut } else { at }
            let end = if mode == 2 { at + cut } else { at + len }
            if start < end { assert(sys.pwrite(fd, &buf[start..end], start as u64).unwrap() == end-start) }
        }
        host.exit(81)
    }
    if let Some(n) = env.get("WRITE_PREFIX", &mut value) {
        let count = str.parse_u32(&value[0..n]).unwrap() as usize
        if count > 0 { assert(sys.pwrite(fd, &buf[0..count], 0).unwrap() == count) }
        if env.get("FAIL_WRITE", &mut value).is_some() { return Err(io_failure()) }
        host.exit(81)
    }
    if let Some(n) = env.get("LOST_SECTOR", &mut value) {
        let at = str.parse_u32(&value[0..n]).unwrap() as usize
        let end = at + 512
        assert(end <= buf.len())
        if at > 0 { assert(sys.pwrite(fd, &buf[0..at], 0).unwrap() == at) }
        if end < buf.len() { assert(sys.pwrite(fd, &buf[end..buf.len()], end as u64).unwrap() == buf.len() - end) }
        host.exit(81)
    }
    Ok(())
}

// A process may disappear between any two bytes of an appended WAL
// transaction. Leave the old index headers in place, just as a crash would.
fn interrupt_append(fd: &Fd, buf: &[u8], offset: usize) -> Result<(), Error> {
    var value: [u8; 32] = [0; 32]
    if let Some(n) = env.get("WAL_PREFIX", &mut value) {
        let amount = str.parse_i64(&value[0..n]).unwrap()
        let cut = if amount < 0 { buf.len() - (-amount) as usize } else { amount as usize }
        assert(cut < buf.len())
        write_fd_at(fd, &buf[0..cut], offset)?
        if env.get("FAIL_WRITE", &mut value).is_some() { return Err(io_failure()) }
        host.exit(81)
    }
    Ok(())
}

fn fail_sync() -> bool {
    var value: [u8; 8] = [0; 8]
    env.get("FAIL_SYNC", &mut value).is_some()
}
GYR
# Select the implementation whose writes are instrumented. The ordinary
# interop binary always uses the default engine for independent recovery.
awk '{print} /^fn open_paged\(/ {print "    if !page_faults() { return Ok(false) }"}' "$root/lib/sqlite/src/page_open.gyr" >faults/src/page_open.gyr
awk '
/save_originals\(p, &name\)\?/ { print; print "    interrupt_at(\"pages-journal\")"; next }
/raw_write\(p.main, d,/ { print; print "        interrupt_at(\"pages-first\")"; next }
/Unlink is the commit point/ { print "    interrupt_at(\"pages-synced\")" }
/p.file_size = p.pages/ { print "    interrupt_at(\"pages-committed\")" }
/if let Err\(e\) = write_frames/ { print "    interrupt_at(\"pages-before-wal\")" }
/if let Err\(e\) = publish_header/ { print "    interrupt_at(\"pages-wal-synced\")" }
/raw_write\(p.main, page,/ { print; print "        interrupt_at(\"pages-backfill\")"; next }
{print}' "$root/lib/sqlite/src/pager_commit.gyr" >faults/src/pager_commit.gyr
awk '
/^fn write_main\(/ { print; print "    interrupt_write(fd, image)?"; next }
/if sys.ftruncate\(fd,/ {
    print "    interrupt_at(\"main-written\")"
    sub(/sys.fsync/, "fail_sync() || sys.fsync")
    print; print "    interrupt_at(\"main-synced\")"; next
}
/if file.write_atomic_mode\(&name, &journal/ { print; print "    interrupt_at(\"journal-published\")"; next }
/if write_main\(fd, image\).is_err/ { print "    interrupt_at(\"journal-synced\")" }
/Unlink is the commit point/ { print "    interrupt_at(\"journal-removed\")" }
{print}' "$root/lib/sqlite/src/journal.gyr" >faults/src/journal.gyr
awk '
/if file.write_atomic_mode\(path, &buf/ {
    print "    interrupt_at(\"wal-before\")"; print; print "    interrupt_at(\"wal-published\")"; next
}
/if file.remove\(name\).is_err/ { print; print "    interrupt_at(\"wal-removed\")"; next }
{print}' "$root/lib/sqlite/src/wal.gyr" >faults/src/wal.gyr
awk '
/write_fd_at\(fd, &buf, offset\)/ { print "    interrupt_append(fd, &buf, offset)?"; print; print "    interrupt_at(\"live-written\")"; next }
/extend_hash\(shm, h.frames, pages\)/ { print; print "    interrupt_at(\"live-hash\")"; next }
/h.pages = pages/ { print "    interrupt_at(\"live-synced\")" }
/write_at\(shm, &h.raw, 48\)/ { print; print "    interrupt_at(\"live-split\")"; next }
/publish_wal_header\(shm, &mut h\)/ { print; print "    interrupt_at(\"live-commit\")"; next }
/write_at\(shm, &n, 96\)/ { print; print "    interrupt_at(\"live-backfill\")"; next }
/publish_wal_header\(shm, h\)/ { print; print "    interrupt_at(\"live-reset\")"; next }
{print}' "$root/lib/sqlite/src/wal_index.gyr" >faults/src/wal_index.gyr
awk '
/publish\(c, store/ { print; print "        interrupt_at(\"group-wal\")"; next }
/sizes\[i\] = result\?/ { print; print "        if i == 0 { interrupt_at(\"group-first\") }"; next }
/if file.remove\(master\).is_err/ {
    print "    interrupt_at(\"group-written\")"; print; print "    interrupt_at(\"group-committed\")"; next
}
{print}' "$root/lib/sqlite/src/super_journal.gyr" >faults/src/super_journal.gyr
"$gyr" build --host native crash/main.gyr -o interrupt

report="SELECT count(*),sum(v),sum(length(data)),sum(k*k),sum(data=zeroblob(370+160*v)) FROM records"
setup="CREATE TABLE records(k INTEGER PRIMARY KEY,v INTEGER,data BLOB);
    CREATE INDEX by_value ON records(v);
    WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<32)
    INSERT INTO records SELECT i,1,zeroblob(530) FROM n;"
edit="BEGIN IMMEDIATE; UPDATE records SET v=2,data=zeroblob(690); COMMIT"
old='32|32|16960|11440|32'
new='32|64|22080|11440|32'
crash_case() {
    kind=$1 point=$2 bytes=$3 expect=$4
    cp "$kind.base" cut.db
    if test -f "$kind.base-wal"; then cp "$kind.base-wal" cut.db-wal; fi
    case $kind in
        checkpoint) sql='PRAGMA wal_checkpoint(TRUNCATE)' ;;
        automatic) sql="PRAGMA wal_autocheckpoint=1; $edit" ;;
        reclaim) sql='PRAGMA incremental_vacuum' ;;
        *) sql=$edit ;;
    esac
    status=0
    expected_status=81
    if test "$kind" = backup; then
        # Snapshot a database with uncheckpointed WAL frames. Only the
        # final backup step can replace the existing destination.
        if test "$point" = power; then
            SECTOR_SEED=$bytes ./interrupt checkpoint.base 'SELECT 1' "$report" cut.db >/dev/null || status=$?
        else
            INTERRUPT_AT=$point ./interrupt checkpoint.base 'SELECT 1' "$report" cut.db >/dev/null || status=$?
        fi
    elif test "$point" = power; then
        SECTOR_SEED=$bytes ./interrupt cut.db "$sql" "$report" >/dev/null || status=$?
    elif test "$kind" = automatic && test "$point" = sync; then
        # The WAL commit succeeded before backfill failed. The caller
        # must see success and the committed WAL must remain recoverable.
        expected_status=0
        FAIL_SYNC=1 ./interrupt cut.db "$sql" "$report" >/dev/null || status=$?
        test -s cut.db-wal
    elif test "$kind" = automatic && test "$point" = failure; then
        expected_status=0
        WRITE_PREFIX=$bytes FAIL_WRITE=1 ./interrupt cut.db "$sql" "$report" >/dev/null || status=$?
        test -s cut.db-wal
    elif test "$point" = sync; then
        expected_status=1
        FAIL_SYNC=1 ./interrupt cut.db "$sql" "$report" >/dev/null 2>error || status=$?
        grep 'disk I/O error' error >/dev/null
    elif test "$point" = failure; then
        # Also fail immediate rollback. Reopening must recover the original.
        expected_status=1
        WRITE_PREFIX=$bytes FAIL_WRITE=1 ./interrupt cut.db "$sql" "$report" >/dev/null 2>error || status=$?
        grep 'disk I/O error' error >/dev/null
    elif test "$point" = sector; then
        LOST_SECTOR=$bytes ./interrupt cut.db "$sql" "$report" >/dev/null || status=$?
    elif test "$point" = prefix; then
        WRITE_PREFIX=$bytes ./interrupt cut.db "$sql" "$report" >/dev/null || status=$?
    else
        INTERRUPT_AT=$point ./interrupt cut.db "$sql" "$report" >/dev/null || status=$?
    fi
    if test "$status" != "$expected_status"; then
        echo "crash point not reached: $kind $point $bytes (status $status)" >&2
        exit 1
    fi
    if test "$point" = power && test "$kind" = rollback; then
        # A second interruption during hot-journal playback must leave
        # recovery repeatable, including for a partially grown database.
        status=0
        SECTOR_SEED=$((bytes+719)) ./interrupt cut.db 'SELECT 1' "$report" >/dev/null || status=$?
        test "$status" = 81
    fi
    # Compare independent recoveries of exactly the same crash state.
    if command -v sqlite3 >/dev/null 2>&1; then
        cp cut.db oracle.db
        for suffix in journal wal; do
            if test -f "cut.db-$suffix"; then cp "cut.db-$suffix" "oracle.db-$suffix"; fi
        done
        sqlite3 -batch -bail oracle.db "PRAGMA integrity_check;$report" >oracle
        printf 'ok\n%s\n' "$expect" >expected
        diff -u expected oracle
        rm -f oracle.db oracle.db-journal oracle.db-shm oracle.db-wal
    fi
    test "$(./interop cut.db 'SELECT 1' "$report")" = "$expect"
    test "$(./interop cut.db 'SELECT 1' 'PRAGMA integrity_check')" = ok
    rm -f cut.db cut.db-journal cut.db-wal cut.db-shm
    cases=$((cases+1))
}

cases=0
sizes="512 4096 65536"
if test "${SQLITE_EXTENDED:-0}" = 1; then sizes="512 1024 2048 4096 8192 16384 32768 65536"; fi
for size in $sizes; do
    ./interop rollback.base "PRAGMA page_size=$size; $setup" "$report" >/dev/null
    cp rollback.base log.base
    ./interop log.base 'PRAGMA journal_mode=WAL' "$report" >/dev/null
    cp log.base automatic.base
    for point in main-written main-synced wal-removed; do
        crash_case automatic "$point" 0 "$new"
    done
    crash_case automatic prefix "$((size+1))" "$new"
    crash_case automatic power "$((size*137+1))" "$new"
    crash_case automatic failure 99 "$new"
    crash_case automatic sync 0 "$new"
    rm -f automatic.base

    # Truncation must roll back to the original freelist before journal
    # deletion and expose the smaller complete file after deletion.
    saved_report=$report
    report='PRAGMA freelist_count'
    free=$(./interop reclaim.base "PRAGMA page_size=$size; PRAGMA auto_vacuum=INCREMENTAL;
        CREATE TABLE t(x); INSERT INTO t VALUES(zeroblob($((size*5)))); DELETE FROM t" "$report")
    test "$free" -gt 0
    for point in journal-published journal-synced main-written main-synced; do
        crash_case reclaim "$point" 0 "$free"
    done
    crash_case reclaim power "$((size*137))" "$free"
    crash_case reclaim prefix 100 "$free"
    crash_case reclaim journal-removed 0 0
    rm -f reclaim.base
    report=$saved_report
    cp log.base checkpoint.base
    ./interop checkpoint.base "$edit" "$report" >/dev/null
    export PAGE_FAULTS=1
    for point in pages-journal pages-first pages-synced; do
        crash_case rollback "$point" 0 "$old"
    done
    crash_case rollback pages-committed 0 "$new"
    crash_case log pages-before-wal 0 "$old"
    crash_case log pages-wal-synced 0 "$new"
    crash_case checkpoint pages-backfill 0 "$new"
    unset PAGE_FAULTS
    cp rollback.base backup.base
    for point in journal-published journal-synced main-written main-synced; do
        crash_case rollback "$point" 0 "$old"
        crash_case backup "$point" 0 "$old"
    done
    crash_case backup journal-removed 0 "$new"
    crash_case backup power "$((size*137))" "$old"
    rm -f backup.base snapshot.db
    crash_case rollback journal-removed 0 "$new"
    crash_case log wal-before 0 "$old"
    crash_case log wal-published 0 "$new"
    for point in main-written main-synced wal-removed; do
        crash_case checkpoint "$point" 0 "$new"
    done
    for n in 0 1 17 24 26 99 100 113 511 512 $((size-1)) "$size" $((size+1)) $((2*size-1)); do
        crash_case rollback prefix "$n" "$old"
        crash_case checkpoint prefix "$n" "$new"
    done
    for n in 0 99 "$size" $((2*size-1)); do
        crash_case rollback failure "$n" "$old"
        crash_case checkpoint failure "$n" "$new"
    done
    crash_case rollback sync 0 "$old"
    crash_case checkpoint sync 0 "$new"
    trials=${SQLITE_POWER_TRIALS:-4}
    n=0
    while test "$n" -lt "$trials"; do
        seed=$((size*16381+n))
        crash_case rollback power "$seed" "$old"
        crash_case checkpoint power "$seed" "$new"
        n=$((n+1))
    done
    if test "${SQLITE_EXTENDED:-0}" = 1; then
        # Sweep every 512-byte sector in the new image, including growth.
        cp rollback.base complete.db
        ./interop complete.db "$edit" "$report" >/dev/null
        length=$(wc -c <complete.db)
        n=0
        while test "$n" -lt "$length"; do
            crash_case rollback sector "$n" "$old"
            crash_case checkpoint sector "$n" "$new"
            n=$((n+512))
        done
        rm -f complete.db
    fi
    rm -f rollback.base log.base checkpoint.base checkpoint.base-wal
done

group_crash() {
    # Each engine gets a separate interrupted transaction. The journals
    # contain absolute filenames and must be recovered in place.
    rm -f group-a.db group-b.db group-a.db-journal group-b.db-journal group-a.db-mj*
    setup="ATTACH 'group-b.db' AS b; CREATE TABLE main.t(v); INSERT INTO main.t VALUES(1);"
    if test "$variant" != empty; then setup="$setup CREATE TABLE b.t(v); INSERT INTO b.t VALUES(2);"; fi
    ./interop group-a.db "$setup" 'SELECT 1' >/dev/null
    status=0
    if test "$variant" = trigger; then
        # The outer UPDATE is in autocommit mode. A TEMP trigger writes
        # the other database, so both files still need one commit point.
        changes="CREATE TEMP TRIGGER mirror AFTER UPDATE ON main.t BEGIN
            UPDATE b.t SET v=2*new.v; END; UPDATE main.t SET v=10"
    else
        changes="BEGIN; UPDATE main.t SET v=10; CREATE TABLE IF NOT EXISTS b.t(v);
            DELETE FROM b.t; INSERT INTO b.t VALUES(20); COMMIT"
    fi
    INTERRUPT_AT=$point ./interrupt group-a.db "ATTACH 'group-b.db' AS b; $changes" 'SELECT 1' >/dev/null || status=$?
    test "$status" = 81
    if test "$point" = group-committed; then a=10 b=20
    elif test "$variant" = empty; then a=1 b=0
    else a=1 b=2; fi
    read_b='SELECT v FROM t'
    if test "$b" = 0; then read_b="SELECT count(*) FROM sqlite_schema WHERE name='t'"; fi
    if test "$engine" = native; then
        sqlite3 -batch -bail group-a.db 'PRAGMA integrity_check;SELECT v FROM t' >observed
        sqlite3 -batch -bail group-b.db "PRAGMA integrity_check;$read_b" >>observed
    else
        ./interop group-a.db 'SELECT 1' 'PRAGMA integrity_check' >observed
        ./interop group-a.db 'SELECT 1' 'SELECT v FROM t' >>observed
        ./interop group-b.db 'SELECT 1' 'PRAGMA integrity_check' >>observed
        ./interop group-b.db 'SELECT 1' "$read_b" >>observed
        for master in group-a.db-mj*; do test ! -f "$master"; done
    fi
    printf 'ok\n%s\nok\n%s\n' "$a" "$b" >expected
    diff -u expected observed
    cases=$((cases+1))
}
for point in group-first group-written group-committed; do
    for variant in existing empty trigger; do
        for engine in gyr native; do
            if test "$engine" = native && ! command -v sqlite3 >/dev/null 2>&1; then continue; fi
            group_crash
        done
    done
done

# WAL commits are per file. Stop just after the first WAL becomes
# durable. Neither an uncommitted WAL nor a rollback-mode member can
# expose the second change, even if its main pages have been written.
for mode in DELETE WAL; do
    for engine in gyr native; do
        if test "$engine" = native && ! command -v sqlite3 >/dev/null 2>&1; then continue; fi
        rm -f mixed-a.db mixed-a.db-* mixed-b.db mixed-b.db-*
        ./interop mixed-a.db 'CREATE TABLE t(v); INSERT INTO t VALUES(1); PRAGMA journal_mode=WAL' 'SELECT 1' >/dev/null
        ./interop mixed-b.db "CREATE TABLE t(v); INSERT INTO t VALUES(2); PRAGMA journal_mode=$mode" 'SELECT 1' >/dev/null
        status=0
        INTERRUPT_AT=group-wal ./interrupt mixed-a.db "ATTACH 'mixed-b.db' AS b; BEGIN;
            UPDATE main.t SET v=10; UPDATE b.t SET v=20; COMMIT" 'SELECT 1' >/dev/null || status=$?
        test "$status" = 81
        for file in mixed-a.db mixed-b.db; do
            if test "$engine" = native; then
                sqlite3 -batch -bail "$file" 'PRAGMA integrity_check;SELECT v FROM t' >observed
            else
                ./interop "$file" 'SELECT 1' 'PRAGMA integrity_check' >observed
                ./interop "$file" 'SELECT 1' 'SELECT v FROM t' >>observed
            fi
            if test "$file" = mixed-a.db; then v=10; else v=2; fi
            printf 'ok\n%s\n' "$v" >expected
            diff -u expected observed
        done
        cases=$((cases+1))
    done
done

if command -v sqlite3 >/dev/null 2>&1; then
    . "$root/test/timeout.sh"
    # Freeze cold copies of the database and WAL before the native process
    # can checkpoint them on exit. The shared index is intentionally absent.
    cat >append-fault.sh <<'SH'
set -eu
cut=$1
expected_status=81
case "$cut" in
    complete) export INTERRUPT_AT=live-written ;;
    error) export WAL_PREFIX=-1 FAIL_WRITE=1; expected_status=1 ;;
    *) export WAL_PREFIX="$cut" ;;
esac
status=0
./interrupt append.db 'UPDATE t SET v=2, payload=zeroblob(16000)' 'SELECT v FROM t' >write-out 2>write-err || status=$?
test "$status" = "$expected_status"
if test "$cut" = error; then grep 'disk I/O error' write-err >/dev/null; fi
cp append.db cold.db
cp append.db-wal cold.db-wal
echo ok >append-status
SH
    append_sizes=512
    if test "${SQLITE_EXTENDED:-0}" = 1; then append_sizes="$sizes"; fi
    for page in $append_sizes; do
        frame=$((page+24))
        for cut in 0 1 4 8 16 23 24 25 $((frame-1)) "$frame" $((frame+1)) -25 -24 -8 -1 error complete; do
            rm -f append.db append.db-wal append.db-shm append-status
            bounded 20 sqlite3 -batch -bail append.db >observed <<SQL || exit $?
PRAGMA page_size=$page;
PRAGMA journal_mode=WAL;
CREATE TABLE t(v,payload);
INSERT INTO t VALUES(1,zeroblob(90));
BEGIN;
SELECT v FROM t;
.shell sh append-fault.sh $cut
SELECT v FROM t;
COMMIT;
PRAGMA integrity_check;
UPDATE t SET v=v+10;
SELECT v FROM t;
PRAGMA integrity_check;
SQL
            test "$(cat append-status)" = ok
            printf 'wal\n1\n1\nok\n11\nok\n' >expected
            diff -u expected observed
            cp cold.db cold-native.db
            cp cold.db-wal cold-native.db-wal
            cold_report='SELECT v,length(payload) FROM t'
            if test "$cut" = complete; then value='2|16000'; else value='1|90'; fi
            printf 'ok\n%s\n' "$value" >expected
            sqlite3 -batch -bail cold-native.db "PRAGMA integrity_check;$cold_report" >observed
            diff -u expected observed
            ./interop cold.db 'SELECT 1' 'PRAGMA integrity_check' >observed
            ./interop cold.db 'SELECT 1' "$cold_report" >>observed
            diff -u expected observed
            rm -f cold.db cold.db-wal cold.db-shm cold-native.db cold-native.db-wal cold-native.db-shm
            cases=$((cases+1))
        done
    done
    # Keep a native connection open throughout the simulated process death.
    # The first header still determines visibility until the copies disagree,
    # at which point SQLite recovers the committed WAL from disk.
    cat >cut-live.sh <<'SH'
set -eu
case "$1" in
    main-written|main-synced|live-backfill|live-reset) sql='PRAGMA wal_checkpoint(TRUNCATE)' ;;
    *) sql='UPDATE t SET v=2' ;;
esac
status=0
INTERRUPT_AT=$1 ./interrupt shared.db "$sql" 'SELECT v FROM t' >/dev/null || status=$?
echo "$status" >shared-status
SH
    for point in live-hash live-synced live-split live-commit main-written main-synced live-backfill live-reset; do
        rm -f shared.db shared.db-wal shared.db-shm shared-status
        case "$point" in
            live-split|live-commit) visible=2 ;;
            *) visible=1 ;;
        esac
        bounded 20 sqlite3 -batch -bail shared.db >observed <<SQL || exit $?
PRAGMA journal_mode=WAL;
CREATE TABLE t(v);
INSERT INTO t VALUES(1);
.shell sh cut-live.sh "$point"
SELECT v FROM t;
PRAGMA integrity_check;
UPDATE t SET v=v+10;
SELECT v FROM t;
PRAGMA integrity_check;
SQL
        test "$(cat shared-status)" = 81
        printf 'wal\n%s\nok\n%s\nok\n' "$visible" "$((visible+10))" >expected
        diff -u expected observed
        test "$(./interop shared.db 'SELECT 1' 'SELECT v FROM t')" = "$((visible+10))"
        cases=$((cases+1))
    done
fi
echo "sqlite: $cases interrupted writes and recovery checks passed"
