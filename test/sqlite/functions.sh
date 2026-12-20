#!/bin/sh
# The caller supplies the Gyr driver and a private working directory.
set -eu
driver=$1
check_function() {
    report=$1
    printf 'checking %s\n' "$report"
    sqlite3 -batch -bail :memory: "$report" >expected
    "$driver" :memory: 'SELECT 1' "$report" >observed
    diff -u expected observed
}

# Compile options describe each build independently. Compare lookup
# semantics using limits common to both and test each list against itself.
if sqlite3 -batch :memory: "SELECT sqlite_compileoption_get(0)" >/dev/null 2>&1; then
    check_function "SELECT sqlite_compileoption_used(NULL),sqlite_compileoption_get(-1),sqlite_compileoption_get(9999),sqlite_compileoption_used('max_attache'),sqlite_compileoption_used('sqlite_omit_imaginary_option')"
    check_function "SELECT count(*) FROM pragma_compile_options() WHERE sqlite_compileoption_used(compile_options)=0"
fi
if sqlite3 -batch :memory: 'SELECT unknown(1),sqlite_log(0,NULL)' >/dev/null 2>&1; then
    check_function "SELECT unknown(),unknown(1,2),sqlite_log(0,NULL)"
fi

check_function "SELECT CASE CAST(1 AS TEXT) WHEN 1 THEN 1 ELSE 0 END,CASE CAST(1 AS INTEGER) WHEN '1' THEN 1 ELSE 0 END"
check_function "SELECT 1+2 ISNULL,1+2 NOTNULL,1+2 NOT NULL,NOT NULL ISNULL,1 ISNULL=0,1 IS NOT NULL=1"
check_function "SELECT '123e2'&255,'123e2'|2,'12e2'<<'1e1',quote('123e2'%9),hex(printf('%c',NULL))"
if sqlite3 -batch -bail :memory: 'SELECT 1 IS DISTINCT FROM TRUE' >/dev/null 2>&1; then
    check_function "SELECT 2 IS TRUE,2 IS (TRUE),2 IS +TRUE,2 IS NOT FALSE,2 IS DISTINCT FROM TRUE,2 IS NOT DISTINCT FROM TRUE"
fi
if sqlite3 -batch -bail :memory: 'SELECT median(1)' >/dev/null 2>&1; then
    sample='WITH t(x) AS (VALUES(2),(4),(NULL),(3),(5))'
    check_function "$sample SELECT quote(median(x)),quote(percentile(x,25)),quote(percentile_cont(x,0.25)),quote(percentile_disc(x,0.25)),quote(median(x) FILTER (WHERE x>2)) FROM t"
    check_function "$sample SELECT x,quote(median(x) OVER (ORDER BY x ROWS 2 PRECEDING)),quote(percentile_cont(x,.25) OVER (ORDER BY x)) FROM t ORDER BY x"
fi
if sqlite3 -batch -bail :memory: "SELECT unistr('')" >/dev/null 2>&1; then
    check_function "SELECT unistr('\0041\u03c0\+01f600\U00000042'),hex(unistr('\D834\DD1E')),hex(unistr('\0000x')),unistr_quote('x\y'),unistr_quote('a'||char(9)||'b'||char(10)||'\c''d')"
    check_function "SELECT printf('%#q',char(9)),printf('%#Q','x'||char(9)),printf('%#Q','x\y'),printf('%#q','x\y')"
fi
if sqlite3 -batch -bail :memory: "SELECT json_error_position('{}')" >/dev/null 2>&1; then
    check_function "SELECT json_error_position('{x:}'),json_error_position('{x:2,}'),json_error_position('[1,,2]'),json_error_position('{\"é\": 1, '),json_error_position(NULL)"
fi
if sqlite3 -batch -bail :memory: "SELECT jsonb_array_insert('[]')" >/dev/null 2>&1; then
    check_function "SELECT json_array_insert('[1,2]','\$[1]',4,'\$[#-1]',3),json(jsonb_array_insert('{}','\$.a[0]',json_array(1))),json_array_insert('[1,2]','\$[3]',1)"
    check_function "SELECT json_error_position(x'13FF'),json_error_position(x'1B00'),json_error_position(x'1BFF'),json_error_position(x'0C'),json_error_position(x'6B133112341332'),json_error_position(x'1C00')"
fi
check_function "SELECT (1,2)=(1,2),(1,2) IS (1,2),(1,2) BETWEEN (1,1) AND (1,3),(1,NULL)<(1,3),(1,NULL)=(2,2),(1,NULL)<(3,2),(1,NULL) IS (1,NULL),('a' COLLATE nocase,1)=('A',1)"
check_function "SELECT (1,2)=(SELECT 1,2),(1,2)=(SELECT 1,2 WHERE 0),(1,2) IN (SELECT 1,2),(1,2) IN (SELECT 3,2),(1,2) IN (SELECT 1,NULL),(1,2) IN (SELECT 2,NULL)"
check_function "WITH s(x,y) AS (VALUES(1,1),(1,2),(2,3)) SELECT x,y,(x,y) IN (SELECT x,y FROM s WHERE y>1),(x,y) IN (SELECT a.x,a.y FROM s a WHERE a.x=s.x) FROM s ORDER BY x,y"
check_function "SELECT ('1',2)=(SELECT CAST(1 AS INTEGER),2),('1',2) IN (SELECT CAST(1 AS INTEGER),2),('a',1) IN (SELECT 'A' COLLATE nocase,1),'1'=(SELECT CAST(1 AS INTEGER)),'1' IN (SELECT CAST(1 AS INTEGER)),'a' IN (SELECT 'A' COLLATE nocase),'a'=(SELECT 'A' COLLATE nocase)"
check_function "SELECT 'a' IN ('A' COLLATE nocase),'a' IN ('A' COLLATE nocase,1),1 IN (VALUES(CAST(1 AS TEXT))),1 IN (CAST(1 AS TEXT))"
check_function "SELECT l.x,r.x FROM (WITH a(x) AS (VALUES(3)) SELECT x FROM (SELECT * FROM a)) AS l,(WITH a(x) AS (WITH b(y) AS (VALUES(5)) SELECT y FROM b) SELECT * FROM a) AS r"
check_function "SELECT sum(n),max(n) FROM (WITH RECURSIVE series(n) AS (VALUES(1) UNION ALL SELECT n+1 FROM series WHERE n<7) SELECT n FROM series) AS tally"

# Open each implementation's schema with the other, including a CTE
# which shadows its enclosing view name and one with forward references.
view_sql="CREATE TABLE source(label TEXT COLLATE NOCASE); INSERT INTO source VALUES('One'); CREATE VIEW words(name) AS WITH later AS (SELECT * FROM first),first AS (SELECT * FROM source) SELECT * FROM later; CREATE VIEW series(n,name) AS WITH RECURSIVE series(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM series WHERE i<4) SELECT i,name FROM series CROSS JOIN words"
view_report="SELECT n,name FROM series WHERE name='one' ORDER BY n"
sqlite3 -batch -bail native-cte-views.db "$view_sql; $view_report" >expected
"$driver" native-cte-views.db "SELECT 1" "$view_report" >observed
diff -u expected observed
"$driver" gyr-cte-views.db "$view_sql" "$view_report" >observed
diff -u expected observed
sqlite3 -batch -bail gyr-cte-views.db "$view_report" >observed
diff -u expected observed
check_function "SELECT (WITH c(x) AS (VALUES(2)) SELECT x FROM c),EXISTS(WITH RECURSIVE s(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM s WHERE i<4) SELECT i FROM s WHERE i=3),('1',2) IN (WITH t(x,y) AS (SELECT CAST(1 AS INTEGER),2) SELECT * FROM t)"

# Correlations must see the current joined tuple and the entire enclosing
# scope, including NULL extensions and columns used only two levels down.
sample="WITH a(x) AS (VALUES(1),(2)), b(y) AS (VALUES(1),(3)), c(z) AS (VALUES('a'),('b'))"
check_function "$sample SELECT x,y,z,(SELECT a.x||b.y||c.z) FROM a,b,c ORDER BY x,y,z"
check_function "$sample SELECT x,y,(SELECT coalesce(a.x,'-')||coalesce(b.y,'-')) FROM a LEFT JOIN b ON EXISTS(SELECT 1 WHERE a.x=b.y) ORDER BY x"
check_function "$sample SELECT x,y FROM a,b WHERE (x,y) IN (SELECT a.x,b.y WHERE y=3) ORDER BY x,y"
check_function "$sample SELECT x,(SELECT (WITH t(v) AS (VALUES(a.x||b.y)) SELECT v FROM t) FROM b ORDER BY y LIMIT 1) FROM a ORDER BY x"
check_function "$sample SELECT x,(WITH RECURSIVE t(v) AS (VALUES(a.x) UNION ALL SELECT v+1 FROM t WHERE v<4) SELECT group_concat(v) FROM t) FROM a ORDER BY x"
check_function "$sample SELECT x,(SELECT x+100 WHERE x=1 UNION ALL SELECT x+200 LIMIT 1) FROM a ORDER BY x"

# Correlated writes see the old row in WHERE and SET, then the changed
# row in RETURNING. Exercise both target aliases and the base name.
setup="CREATE TABLE t(k INTEGER PRIMARY KEY, n); CREATE TABLE rates(id, r);
INSERT INTO t VALUES(1,10),(2,20),(3,30); INSERT INTO rates VALUES(1,2),(1,3),(3,4);"
edit="UPDATE t AS item SET n=item.n*(SELECT sum(r) FROM rates WHERE id=item.k) WHERE EXISTS(SELECT 1 FROM rates WHERE id=item.k)"
for report in \
    "$edit RETURNING (SELECT t.k||':'||t.n)" \
    "DELETE FROM t AS item WHERE item.k IN (SELECT id FROM rates WHERE r<=item.n/5) RETURNING (SELECT t.k||':'||t.n)" \
    "UPDATE t SET n=(WITH q(x) AS (SELECT t.n+t.k) SELECT x FROM q) RETURNING k,n"
do
    echo "checking $report"
    printf '%s\n%s;\n' "$setup" "$report" | sqlite3 -batch -bail :memory: >expected
    "$driver" :memory: "$setup" "$report" >observed
    diff -u expected observed
done

setup="CREATE TABLE dst(k PRIMARY KEY,n,s); CREATE TABLE src(k,v);
INSERT INTO dst VALUES(1,10,'a'),(2,20,'z'); INSERT INTO src VALUES(1,4),(2,5);"
for report in \
    "UPDATE dst AS d SET (n,s)=(SELECT d.n+q.v,d.s||q.v) FROM (SELECT * FROM src) q WHERE d.k=q.k RETURNING k,n,s" \
    "INSERT INTO dst VALUES(1,5,'b'),(2,-1,'c'),(3,8,'d') ON CONFLICT(k) DO UPDATE SET (n,s)=(SELECT dst.n+excluded.n,dst.s||excluded.s) WHERE (SELECT excluded.n>0) RETURNING (SELECT dst.n||dst.s)" \
    "INSERT INTO dst VALUES(1,3,'!'),(2,4,'!') ON CONFLICT DO UPDATE SET n=(SELECT n+excluded.n) RETURNING k,n"
do
    echo "checking $report"
    printf '%s\n%s;\n' "$setup" "$report" | sqlite3 -batch -bail :memory: >expected
    "$driver" :memory: "$setup" "$report" >observed
    diff -u expected observed
done

# Forced scans must read the index order and apply its partial predicate.
setup="CREATE TABLE t(k INTEGER PRIMARY KEY,v TEXT UNIQUE,active);
CREATE INDEX by_value ON t(v COLLATE NOCASE DESC);
CREATE INDEX active_only ON t(k DESC) WHERE active=1;
INSERT INTO t VALUES(2,'z',1),(3,'a',0),(1,'C',1);"
for report in \
    "SELECT k FROM t INDEXED BY by_value" \
    "SELECT k FROM t NOT INDEXED" \
    "SELECT a.v FROM t AS a INDEXED BY active_only WHERE a.k>0 AND (a.active=1)" \
    "SELECT a.k,b.v FROM t a INDEXED BY by_value JOIN t b NOT INDEXED ON a.k=b.k"
do
    echo "checking $report"
    printf '%s\n%s;\n' "$setup" "$report" | sqlite3 -batch -bail :memory: >expected
    "$driver" :memory: "$setup" "$report" >observed
    diff -u expected observed
done

# Check key tie-breaks, text encoding, partial membership and expressions.
if test "${SQLITE_EXTENDED:-0}" = 1; then
    n=0
    for suffix in "" "WITHOUT ROWID"; do
        for enc in UTF-8 UTF-16LE UTF-16BE; do
            for key in 'a COLLATE NOCASE DESC,b' 'b DESC,a DESC' 'length(a) DESC,k' 'lower(a),b DESC'; do
                setup="PRAGMA encoding='$enc'; CREATE TABLE t(k INT PRIMARY KEY, a TEXT, b INT, active INT) $suffix; INSERT INTO t VALUES (1,'X',2,1),(3,'x',9,0),(2,'X',2,1),(4,'abc',3,1),(6,'🐈',1,1),(5,'🐈',NULL,0); CREATE INDEX custom ON t($key); CREATE INDEX part ON t($key) WHERE active=1;"
                for scan in 'INDEXED BY custom' 'INDEXED BY part WHERE active=1' 'NOT INDEXED'; do
                    query="SELECT k,a,b FROM t $scan"
                    # WITHOUT ROWID permits a covering index even with NOT
                    # INDEXED. Compare its rows with an explicit ordering.
                    if test "$scan" = "NOT INDEXED" && test -n "$suffix"; then query="$query ORDER BY k"; fi
                    sqlite3 -batch -bail :memory: "$setup $query" >expected
                    "$driver" :memory: "$setup" "$query" >actual
                    diff -u expected actual || { echo "$setup $query"; exit 1; }
                    n=$((n+1))
                done
            done
        done
    done
    echo "sqlite: $n index scans matched"
fi
