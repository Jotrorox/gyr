#!/bin/sh
# The caller supplies the Gyr interop driver and runs in an isolated directory.
set -eu
driver=$1
if ! sqlite3 -batch -bail :memory: "CREATE VIRTUAL TABLE docs USING fts5(body)" >/dev/null 2>&1; then exit 0; fi
seed="CREATE VIRTUAL TABLE docs USING fts5(title, body, tag UNINDEXED, prefix='2 3', prefix=1);
INSERT INTO docs(rowid,title,body,tag) VALUES(-7,'Café','a blue house','hidden'),(2,'Blue','blue house on a hill','hidden'),(99,'More','red houses','hidden'),(105,'ΣΙΓΜΑ',NULL,NULL);"
sqlite3 -batch -bail native-fts.db "$seed"
"$driver" gyr-fts.db "$seed" 'SELECT 1' >/dev/null
for report in \
    "PRAGMA table_xinfo(docs)" \
    "SELECT rowid FROM docs('NEAR(blue hill,3)') ORDER BY rowid" \
    "SELECT rowid,snippet(docs,1,'<','>','...',10) FROM docs WHERE docs MATCH 'house*' ORDER BY rowid" \
    "SELECT rowid FROM docs WHERE docs MATCH 'title:cafe OR σιγμα' ORDER BY rowid" \
    "SELECT rowid FROM docs WHERE docs MATCH 'house* NOT (red OR cafe)' ORDER BY rowid" \
    "SELECT rowid FROM docs WHERE body MATCH '^blue + house' ORDER BY rowid" \
    "SELECT rowid FROM docs WHERE docs MATCH 'hidden' ORDER BY rowid" \
    "SELECT rowid,highlight(docs,1,'[',']'),printf('%.9f',bm25(docs,2.0)) FROM docs WHERE docs MATCH 'blue' ORDER BY rank,rowid" \
    "SELECT rowid,highlight(docs,1,'[',']') FROM docs WHERE docs MATCH '\"blue house\"' ORDER BY rowid"
do
    echo "checking $report"
    sqlite3 -batch -bail native-fts.db "$report" >expected
    "$driver" native-fts.db 'SELECT 1' "$report" >observed
    diff -u expected observed
    sqlite3 -batch -bail gyr-fts.db "$report" >observed
    diff -u expected observed
done
# More than one FTS5 leaf, long postings, and rowids spanning varint sizes.
"$driver" native-fts.db "DELETE FROM docs; WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<1050) INSERT INTO docs SELECT 'thing'||i,'Café world ΣΙΓΜΑ','hidden' FROM n" "SELECT count(*) FROM docs WHERE docs MATCH 'cafe'" >observed
test "$(cat observed)" = 1050
sqlite3 -batch -bail native-fts.db "INSERT INTO docs(docs) VALUES('integrity-check'); PRAGMA integrity_check; SELECT count(*) FROM docs WHERE docs MATCH 'cafe'; UPDATE docs SET body='changed' WHERE rowid=12;" >observed
printf 'ok\n1050\n' >expected
diff -u expected observed
"$driver" native-fts.db 'ALTER TABLE docs RENAME TO entries' "SELECT rowid FROM entries WHERE entries MATCH 'changed'" >observed
test "$(cat observed)" = 12
sqlite3 -batch -bail native-fts.db "INSERT INTO entries(entries) VALUES('integrity-check'); PRAGMA integrity_check;" >observed
test "$(cat observed)" = ok

# Check the index independently of the materialized MATCH implementation.
for tokenizer in ascii porter 'porter unicode61 remove_diacritics 2' 'porter ascii' 'unicode61 remove_diacritics 0' 'unicode61 remove_diacritics 1' 'unicode61 remove_diacritics 2' trigram 'trigram case_sensitive 0' 'trigram case_sensitive 1'; do
    schema="CREATE VIRTUAL TABLE docs USING fts5(x,tokenize='$tokenizer');"
    sqlite3 -batch -bail :memory: "$schema" >/dev/null 2>&1 || continue
    echo "checking FTS5 $tokenizer"
    rm -f token.db
    seed="$schema INSERT INTO docs VALUES('Café société'),('CAFÉ'),('Càfe'),('İstanbul and ộ'),('Quick brown fox'),('café'),('snow☃雪'),('雪と家'),('abc'),('corrected running wolf wolves ayying caresses relational'),('');"
    report="SELECT rowid,x FROM docs WHERE docs MATCH 'café OR cafe OR caf OR row OR 雪と家 OR correcting OR ai' ORDER BY rowid"
    "$driver" token.db "$seed" "$report" >observed
    sqlite3 -batch -bail token.db "INSERT INTO docs(docs) VALUES('integrity-check');$report" >expected
    diff -u expected observed
    "$driver" token.db 'SELECT 1' "$report" >observed
    diff -u expected observed
done

# Vocabulary queries must see the latest contents and count positions
# independently of prefix entries and UNINDEXED columns.
for mode in row col instance; do
    echo "checking fts5vocab $mode"
    schema="CREATE VIRTUAL TABLE vocab USING fts5vocab('docs','$mode')"
    report='SELECT rowid,* FROM vocab ORDER BY rowid'
    "$driver" gyr-fts.db "$schema" "$report" >observed
    sqlite3 -batch -bail gyr-fts.db "$report" >expected
    diff -u expected observed
    sqlite3 -batch -bail gyr-fts.db "INSERT INTO docs(title,body) VALUES('Cats','cats and dogs'); $report" >expected
    "$driver" gyr-fts.db 'SELECT 1' "$report" >observed
    diff -u expected observed
    "$driver" gyr-fts.db 'DROP TABLE vocab' 'SELECT 1' >/dev/null
done

# SQLite independently decodes the reduced-detail doclists written by Gyr.
# Include repeated terms and prefixes, negative rowids and a zero rowid.
for detail in full column none; do
    for sizes in 0 1; do
        echo "checking FTS5 detail=$detail columnsize=$sizes"
        seed="CREATE VIRTUAL TABLE docs USING fts5(title, body, tag UNINDEXED, detail=$detail, columnsize=$sizes, prefix='1 2');
        INSERT INTO docs(rowid,title,body,tag) VALUES(-1,'blue blue','Blue hill','none'),(0,'Café','blush blå','blue'),(9,'house','blue blue','x'),(377,NULL,NULL,NULL);
        CREATE VIRTUAL TABLE terms USING fts5vocab(docs,row);
        CREATE VIRTUAL TABLE columns USING fts5vocab(docs,col);
        CREATE VIRTUAL TABLE hits USING fts5vocab(docs,instance);"
        report="SELECT rowid,highlight(docs,1,'<','>'),printf('%.9f',bm25(docs)) FROM docs WHERE docs MATCH 'bl*' ORDER BY rowid"
        rm -f detail.db
        "$driver" detail.db "$seed" "$report" >observed
        sqlite3 -batch -bail detail.db "INSERT INTO docs(docs) VALUES('integrity-check');$report" >expected
        diff -u expected observed
        rm -f detail.db
        sqlite3 -batch -bail detail.db "$seed"
        "$driver" detail.db "INSERT INTO docs(docs) VALUES('integrity-check')" 'SELECT 1' >/dev/null
        for table in terms columns hits; do
            query="SELECT rowid,* FROM $table ORDER BY rowid"
            sqlite3 -batch -bail detail.db "$query" >expected
            "$driver" detail.db 'SELECT 1' "$query" >observed
            diff -u expected observed
        done
        "$driver" detail.db "DELETE FROM docs WHERE rowid=9; UPDATE docs SET body='blue sea' WHERE rowid=0" "$report" >observed
        sqlite3 -batch -bail detail.db "INSERT INTO docs(docs) VALUES('integrity-check');$report" >expected
        diff -u expected observed
    done
done

# External-content tables do not index pre-existing rows until rebuild.
# Validate the synthesized postings against SQLite's source-table checksum.
seed="CREATE TABLE src(id INTEGER PRIMARY KEY, title, body);
INSERT INTO src VALUES (3,'blue','ocean waves'),(11,'blue sky','blue sea');
CREATE VIRTUAL TABLE docs USING fts5(title, body, content='src', content_rowid='id', prefix='2 3');
CREATE TRIGGER ins AFTER INSERT ON src BEGIN INSERT INTO docs(rowid,title,body) VALUES(new.id,new.title,new.body); END;
CREATE TRIGGER del AFTER DELETE ON src BEGIN INSERT INTO docs(docs,rowid,title,body) VALUES('delete',old.id,old.title,old.body); END;
CREATE TRIGGER upd AFTER UPDATE ON src BEGIN
    INSERT INTO docs(docs,rowid,title,body) VALUES('delete',old.id,old.title,old.body);
    INSERT INTO docs(rowid,title,body) VALUES(new.id,new.title,new.body);
END;"
report="SELECT rowid,title,body FROM docs WHERE docs MATCH 'blue' ORDER BY rowid"
for owner in native gyr; do
    echo "checking external FTS5 with $owner schema"
    db=external-fts-$owner.db
    if test "$owner" = native; then
        sqlite3 -batch -bail "$db" "$seed"
    else
        "$driver" "$db" "$seed" 'SELECT 1' >/dev/null
    fi
    "$driver" "$db" 'SELECT 1' "$report" >observed
    test ! -s observed
    "$driver" "$db" "INSERT INTO docs(docs) VALUES('rebuild')" "$report" >observed
    sqlite3 -batch -bail "$db" "INSERT INTO docs(docs,rank) VALUES('integrity-check',1);$report" >expected
    diff -u expected observed
    "$driver" "$db" "INSERT INTO src VALUES(17,'blue land','hills'); UPDATE src SET title='sky',body='blue clouds' WHERE id=3; DELETE FROM src WHERE id=11" "$report" >observed
    sqlite3 -batch -bail "$db" "INSERT INTO docs(docs,rank) VALUES('integrity-check',1);$report" >expected
    diff -u expected observed
    sqlite3 -batch -bail "$db" "INSERT INTO src VALUES(23,'blue horizon','sea'); $report" >expected
    "$driver" "$db" "INSERT INTO docs(docs) VALUES('optimize')" "$report" >observed
    diff -u expected observed
    sqlite3 -batch -bail "$db" "INSERT INTO docs(docs,rank) VALUES('integrity-check',1)"
done

# Read native position lists and reconstruct a fresh segment without
# storing source text. Preserve term frequencies across deletion and reopen.
seed="CREATE VIRTUAL TABLE docs USING fts5(title, body,tag UNINDEXED, content='', prefix='2 3'); INSERT INTO docs(rowid,title,body,tag) VALUES(-3,'blue blue','ocean waves','tag'),(0,'Café','café blue',NULL),(11,'blue sky','blue sea','blue'),(12,NULL,NULL,NULL);CREATE VIRTUAL TABLE v USING fts5vocab(docs,instance);"
report="SELECT rowid, title, body, printf('%.9f',bm25(docs)) FROM docs WHERE docs MATCH 'blue' ORDER BY rowid"
for owner in native gyr; do
    echo "checking contentless FTS5 with $owner schema"
    db=cl-$owner.db
    if test "$owner" = native; then sqlite3 -batch -bail "$db" "$seed"; else "$driver" "$db" "$seed" "$report" >/dev/null; fi
    sqlite3 -batch -bail "$db" "INSERT INTO docs(docs) VALUES('integrity-check');$report" >expected
    "$driver" "$db" 'SELECT 1' "$report" >observed
    diff -u expected observed
    sqlite3 -batch -bail "$db" "INSERT INTO docs(title,body) VALUES('blue lake','hills'); SELECT * FROM v ORDER BY rowid" >expected
    "$driver" "$db" "INSERT INTO docs(docs) VALUES('optimize')" "SELECT * FROM v ORDER BY rowid" >observed
    diff -u expected observed
    "$driver" "$db" "INSERT INTO docs(docs,rowid,title,body) VALUES('delete',0,'Café','café blue'); INSERT INTO docs(title,body) VALUES('ocean','blue blue')" "$report" >observed
    sqlite3 -batch -bail "$db" "INSERT INTO docs(docs) VALUES('integrity-check');$report" >expected
    diff -u expected observed
done

# Newer sqlite3 shells protect shadow tables by default. Allow direct
# writes only in the connection used to damage a disposable test fixture.
damage_index() {
    sqlite3 -batch -bail "$1" '.dbconfig defensive off' "$2" >/dev/null
}

# Do not republish partially decoded or unbounded indexes.
for damage in \
    "UPDATE docs_data SET block=x'0000FFFF00' WHERE id>10" \
    "UPDATE docs_data SET block=x'00000009FF3021000004' WHERE id>10" \
    "UPDATE docs_data SET block=x'0000000A0230610102FF04' WHERE id>10" \
    "UPDATE docs_data SET block=x'00000000FFFFFFFFFFFFFFFFFF' WHERE id=10" \
    "UPDATE docs_idx SET pgno=48" \
    "UPDATE docs_idx SET term=x'FF'" \
    "UPDATE docs_docsize SET sz=x'FFFFFFFFFFFFFFFFFF'"
do
    cp cl-gyr.db damaged.db
    damage_index damaged.db "$damage"
    cp damaged.db before.db
    if "$driver" damaged.db "INSERT INTO docs(title) VALUES('test')" 'SELECT 1' >observed 2>diagnostic; then
        echo "accepted damaged FTS5 index: $damage" >&2
        exit 1
    else
        test "$?" -eq 1
    fi
    cmp before.db damaged.db
done

# Older SQLite versions predate the v2 segment structure and tombstones.
if sqlite3 -batch -bail :memory: "CREATE VIRTUAL TABLE t USING fts5(x,content='',contentless_delete=1)" >/dev/null 2>&1; then
    seed="create virtual table t using fts5(x,y,content='',contentless_delete=1);insert into t(rowid,x,y) values(1,'hello foo bar foo','world'),(4,'foo','bar'),(6,'',null); insert into t(rowid,x,y) values(9,'bye','hello'); update t set x='dog',y='cat' where rowid=1;create virtual table v using fts5vocab(t,instance);"
    for owner in native gyr; do
        echo "checking contentless-delete FTS5 with $owner schema"
        db=delete-$owner.db
        if test "$owner" = native; then sqlite3 -batch -bail "$db" "$seed"; else "$driver" "$db" "$seed" "select rowid from t where t match 'dog'" >/dev/null; fi
        sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); select * from v order by rowid" >expected
        "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "select * from v order by rowid" >observed
        diff -u expected observed
        "$driver" "$db" "delete from t where rowid=4;update t set x='rain',y='cloud' where rowid=9; insert into t(x,y) values('blue sky','blue sea')" "select * from v order by rowid" >observed
        sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); select * from v order by rowid" >expected
        diff -u expected observed
        sqlite3 -batch -bail "$db" "update t set x='flower',y='sun' where rowid=9;insert into t(t) values('optimize'); select * from v order by rowid" >expected
        "$driver" "$db" "INSERT INTO t(t) VALUES('optimize')" "select * from v order by rowid" >observed
        diff -u expected observed
        sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check')"
    done
fi

# Exercise both forms of continuation. A single position list exceeds
# the leaf offset range, while many rowids require absolute-id restarts
# and SQLite may add optional doclist indexes to speed up seeks.
for mode in long many; do
    if test "$mode" = long; then
        create="INSERT INTO t(x) VALUES(replace(hex(zeroblob(60000)),'0','zz ')||'xx yy'),('zz'),('zz'),('aa')"
    else
        create="WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<4600) INSERT INTO t SELECT 'zz xx yy zz abc' FROM n"
    fi
    seed="CREATE VIRTUAL TABLE t USING fts5(x,content='');$create"
    for owner in native gyr; do
        echo "checking FTS5 split postings $mode with $owner schema"
        db=split-$mode-$owner.db
        if test "$owner" = native; then sqlite3 -batch -bail "$db" "$seed"; else "$driver" "$db" "$seed" "SELECT 1" >/dev/null; fi
        report="SELECT count(*) FROM t WHERE t MATCH 'zz'"
        sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check');$report" >expected
        "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "$report" >observed
        diff -u expected observed
        "$driver" "$db" "INSERT INTO t(x) VALUES('zz new')" "$report" >observed
        sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check');$report" >expected
        diff -u expected observed
    done
done

# Check native segment priority, tombstones, prefix postings, and
# same-length content corruption without repairing the damaged file.
for detail in full column none; do
    echo "checking FTS5 integrity-check detail=$detail"
    db=check-$detail.db
    sqlite3 -batch -bail "$db" "CREATE VIRTUAL TABLE t USING fts5(x,y,detail=$detail,prefix='1 2');
        INSERT INTO t(rowid,x,y) VALUES(1,'hello foo bar foo','world'),(4,'foo','bar'),(6,'',null);
        UPDATE t SET x='foo updated' WHERE rowid=1; DELETE FROM t WHERE rowid=4;"
    "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" 'SELECT 1' >/dev/null
    damage_index "$db" "UPDATE t_content SET c0='foo changed' WHERE id=1"
    cp "$db" before.db
    if "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" 'SELECT 1' >observed 2>diagnostic; then
        echo "FTS5 integrity-check accepted changed content" >&2
        exit 1
    else
        test "$?" -eq 1
    fi
    cmp before.db "$db"
done

# Split reduced-detail and prefix indexes across the rowid sign boundary.
for detail in full column none; do
    seed="CREATE VIRTUAL TABLE t USING fts5(x,y,detail=$detail,columnsize=0,prefix='1 2'); WITH RECURSIVE n(i) AS (VALUES(-4200) UNION ALL SELECT i+1 FROM n WHERE i<600) INSERT INTO t(rowid,x,y) SELECT i,'hello world', 'hello foo bar zzz' FROM n;"
    for owner in native gyr; do
        echo "checking split FTS5 detail=$detail with $owner schema"
        db=sp-$detail-$owner.db
        if test "$owner" = native; then sqlite3 -batch -bail "$db" "$seed"; else "$driver" "$db" "$seed" "SELECT 1" >/dev/null; fi
        report="SELECT count(*) FROM t WHERE t MATCH 'zz*' AND rowid>=-10"
        sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check');$report" >expected
        "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "$report" >observed
        diff -u expected observed
    done
done

# Check the token stream itself. A shared error in the Gyr document and
# query tokenizers could otherwise produce a matching search result.
for tokenizer in "unicode61 remove_diacritics 2 tokenchars '-_☃' separators 'Z1'" \
    "unicode61 tokenchars ' ' separators 'é'" "porter ascii tokenchars '._'" \
    "ascii separators '_' tokenchars '._'" "unicode61 tokenchars ''''" \
    "trigram remove_diacritics 1" "trigram case_sensitive 0 remove_diacritics 2"; do
    schema="CREATE VIRTUAL TABLE docs USING fts5(x,tokenize=\"$tokenizer\");"
    sqlite3 -batch -bail :memory: "$schema" >/dev/null 2>&1 || continue
    echo "checking FTS5 tokenizer $tokenizer"
    rm -f custom-token.db
    seed="$schema CREATE VIRTUAL TABLE v USING fts5vocab(docs,instance);
        INSERT INTO docs VALUES('a-b_CZde1snow☃day'),('CAFÉ bcộd éfg'),('X_Y.Z run running'),('couldn''t work');"
    report="SELECT doc,offset,term FROM v ORDER BY doc,offset"
    sqlite3 -batch -bail :memory: "$seed $report" >expected
    "$driver" custom-token.db "$seed" "$report" >observed
    diff -u expected observed
    sqlite3 -batch -bail custom-token.db "INSERT INTO docs(docs) VALUES('integrity-check'); $report" >observed
    diff -u expected observed
    "$driver" custom-token.db "INSERT INTO docs(docs) VALUES('integrity-check')" "$report" >observed
    diff -u expected observed
done

# A one-step native merge leaves old separator keys and partially consumed
# leaves. Disjoint ranges also produce fully consumed (first=last=0) inputs.
for mode in regular contentless tombstones; do
    case "$mode" in
        regular) options="" ;;
        contentless) options=",content=''" ;;
        tombstones) options=",content='',contentless_delete=1" ;;
    esac
    schema="CREATE VIRTUAL TABLE t USING fts5(x $options);"
    sqlite3 -batch -bail :memory: "$schema" >/dev/null 2>&1 || continue
    echo "checking incremental FTS5 merge $mode"
    db=partial-$mode.db
    sqlite3 -batch -bail "$db" "$schema INSERT INTO t(t,rank) VALUES('pgsz',256); INSERT INTO t(t,rank) VALUES('automerge',0)"
    for prefix in aa bb cc dd; do
        sqlite3 -batch -bail "$db" "WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<100) INSERT INTO t(x) SELECT '$prefix'||i FROM n"
    done
    sqlite3 -batch -bail "$db" "INSERT INTO t(t,rank) VALUES('merge',3)"
    if test "$mode" != contentless; then
        sqlite3 -batch -bail "$db" "DELETE FROM t WHERE rowid IN (1,2,27,128,191,217,354); UPDATE t SET x='aa42' WHERE rowid=115"
    fi
    report="SELECT count(*),sum(rowid) FROM t WHERE t MATCH 'aa* OR bb* OR dd*'"
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check');$report" >expected
    "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "$report" >observed
    diff -u expected observed
    sqlite3 -batch -bail "$db" "SELECT k,v FROM t_config ORDER BY k" >expected
    "$driver" "$db" "INSERT INTO t(t,rank) VALUES('merge',-1)" "SELECT k,v FROM t_config ORDER BY k" >observed
    diff -u expected observed
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); INSERT INTO t(x) VALUES('aa123'); $report" >expected
    "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "$report" >observed
    diff -u expected observed
done

# Format-5 secure deletions leave blank leaves and can move a term's first
# live rowid several pages beyond the term. The old seek keys remain valid.
if sqlite3 -batch -bail :memory: "CREATE VIRTUAL TABLE t USING fts5(x); INSERT INTO t(t,rank) VALUES('secure-delete',1)" >/dev/null 2>&1; then
    echo "checking FTS5 secure-delete sparse leaves"
    db=secure-fts.db
    sqlite3 -batch -bail "$db" "CREATE VIRTUAL TABLE t USING fts5(x);
        INSERT INTO t(t,rank) VALUES('secure-delete',1); INSERT INTO t(t,rank) VALUES('pgsz',64);
        WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<100) INSERT INTO t SELECT 'hello world' FROM n;
        DELETE FROM t WHERE rowid<99; INSERT INTO t(t) VALUES('integrity-check')"
    "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "SELECT count(*) FROM t WHERE t MATCH 'hello'" >observed
    test "$(cat observed)" = 2
    sqlite3 -batch -bail "$db" "DELETE FROM t WHERE rowid>=99"
    "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check'); INSERT INTO t(x) VALUES('hello new')" "SELECT count(*) FROM t WHERE t MATCH 'hello'" >observed
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); SELECT count(*) FROM t WHERE t MATCH 'hello'" >expected
    diff -u expected observed
fi

if sqlite3 -batch -bail :memory: "CREATE VIRTUAL TABLE t USING fts5(x,content='',contentless_delete=1)" >/dev/null 2>&1; then
    echo "checking FTS5 tombstone hash pages"
    db=tombstone-fts.db
    sqlite3 -batch -bail "$db" "CREATE VIRTUAL TABLE t USING fts5(x,content='',contentless_delete=1);
        INSERT INTO t(t,rank) VALUES('pgsz',256); INSERT INTO t(t,rank) VALUES('deletemerge',0);
        WITH RECURSIVE n(i) AS (VALUES(0) UNION ALL SELECT i+1 FROM n WHERE i<4000) INSERT INTO t(rowid,x) SELECT i,'zz' FROM n;
        DELETE FROM t WHERE rowid<2200;
        INSERT INTO t(rowid,x) VALUES(-1,'zz'),(123456789012,'zz'),(5001,'zz');
        DELETE FROM t WHERE rowid IN (-1,123456789012); INSERT INTO t(t) VALUES('integrity-check')"
    "$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "SELECT count(*) FROM t WHERE t MATCH 'zz'" >observed
    test "$(cat observed)" = 1802
    for damage in "x'04000000'" "zeroblob(length(block))" "x'04000000000000000000000000000000'"; do
        cp "$db" damaged-tombstones.db
        damage_index damaged-tombstones.db "UPDATE t_data SET block=$damage WHERE id=(SELECT min(id) FROM t_data WHERE id>(1<<53))"
        cp damaged-tombstones.db before.db
        if "$driver" damaged-tombstones.db "INSERT INTO t(x) VALUES('changed')" 'SELECT 1' >observed 2>diagnostic; then
            echo "accepted damaged FTS5 tombstones" >&2
            exit 1
        else
            test "$?" -eq 1
        fi
        cmp before.db damaged-tombstones.db
    done
fi

# A small segment page size produces multiple doclist-index levels. The
# jump targets and first absolute rowids must agree with the lower level.
echo "checking FTS5 multi-level doclist index"
db=seek-fts.db
sqlite3 -batch -bail "$db" "CREATE VIRTUAL TABLE t USING fts5(x,content='');
    INSERT INTO t(t,rank) VALUES('pgsz',32);
    WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<4000) INSERT INTO t SELECT 'hello world' FROM n;
    INSERT INTO t(t) VALUES('integrity-check')"
"$driver" "$db" "INSERT INTO t(t) VALUES('integrity-check')" "SELECT count(*) FROM t WHERE t MATCH 'hello'" >observed
test "$(cat observed)" = 4000
for damage in \
    "UPDATE t_data SET block=x'000201' WHERE id=(SELECT max(id) FROM t_data)" \
    "DELETE FROM t_data WHERE id=(SELECT min(id) FROM t_data WHERE (id & (1<<36))!=0)" \
    "UPDATE t_idx SET pgno=pgno-1 WHERE (pgno & 1)!=0"
do
    cp "$db" damaged-seek.db
    damage_index damaged-seek.db "$damage"
    cp damaged-seek.db before.db
    if "$driver" damaged-seek.db "INSERT INTO t(x) VALUES('changed')" 'SELECT 1' >observed 2>diagnostic; then
        echo "accepted damaged FTS5 doclist index" >&2
        exit 1
    else
        test "$?" -eq 1
    fi
    cmp before.db damaged-seek.db
done

# Both engines write the same index, one bounded merge step at a time.
# Check the continuation state after reopening and validate all postings
# with SQLite, including long prefix lists and reduced-detail records.
for mode in regular none column prefix contentless tombstones; do
    case "$mode" in
        regular) options="" ;;
        none|column) options=",detail=$mode" ;;
        prefix) options=",prefix='2 3'" ;;
        contentless) options=",content=''" ;;
        tombstones) options=",content='',contentless_delete=1" ;;
    esac
    schema="CREATE VIRTUAL TABLE t USING fts5(x $options);"
    sqlite3 -batch -bail :memory: "$schema" >/dev/null 2>&1 || continue
    echo "checking resumable FTS5 merge $mode"
    db=resume-$mode.db
    setup="$schema INSERT INTO t(t,rank) VALUES('pgsz',128); INSERT INTO t(t,rank) VALUES('automerge',0);"
    for prefix in aa bb cc dd; do
        setup="$setup WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<100) INSERT INTO t(x) SELECT '$prefix'||i FROM n;"
    done
    report="SELECT count(DISTINCT segid) FROM t_idx"
    "$driver" "$db" "$setup" "$report" >observed
    test "$(cat observed)" = 4
    "$driver" "$db" "INSERT INTO t(t,rank) VALUES('merge',1)" "$report" >observed
    test "$(cat observed)" = 5
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); INSERT INTO t(t,rank) VALUES('merge',1); $report" >observed
    test "$(cat observed)" = 5
    query="SELECT count(*),sum(rowid) FROM t WHERE t MATCH 'aa* OR dd*'"
    "$driver" "$db" "INSERT INTO t(t,rank) VALUES('merge',1); INSERT INTO t(t) VALUES('integrity-check')" "$query" >observed
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); $query" >expected
    diff -u expected observed
    "$driver" "$db" "INSERT INTO t(t,rank) VALUES('merge',1000)" "$report" >observed
    test "$(cat observed)" = 1
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); $query" >observed
    diff -u expected observed
done

# A negative-rank merge also purges tombstones when only one segment
# remains. A caller can use the change count to distinguish work from
# the single-row no-op that ends a merge loop.
if sqlite3 -batch -bail :memory: "CREATE VIRTUAL TABLE t USING fts5(x,content='',contentless_delete=1)" >/dev/null 2>&1; then
    echo "checking single-segment FTS5 purge and merge progress"
    db=single-merge.db
    sqlite3 -batch -bail "$db" "CREATE VIRTUAL TABLE t USING fts5(x,content='',contentless_delete=1);
        INSERT INTO t(t,rank) VALUES('deletemerge',0);
        INSERT INTO t(x) VALUES('blue'),('green');
        DELETE FROM t WHERE rowid=1"
    "$driver" "$db" "INSERT INTO t(t,rank) VALUES('merge',-1)" "SELECT total_changes()>1" >observed
    test "$(cat observed)" = 1
    "$driver" "$db" "INSERT INTO t(t,rank) VALUES('merge',1)" "SELECT total_changes()" >observed
    test "$(cat observed)" = 1
    sqlite3 -batch -bail "$db" "INSERT INTO t(t) VALUES('integrity-check'); SELECT rowid FROM t WHERE t MATCH 'blue OR green'" >observed
    test "$(cat observed)" = 2
fi
