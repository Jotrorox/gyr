# MariaDB and MySQL in Gyr

`mysql` is a pure Gyr client for the [classic client/server protocol](https://mariadb.com/docs/server/reference/clientserver-protocol/1-connecting/connection).
It runs over an asynchronous `std.stream.Stream` and uses Gyr's standard
library for packet I/O, password authentication and TLS. It has no native
client library, external package or runtime command dependency.

Run `gyr lib add mysql` and enable the standard library's TLS feature.
The relevant application manifest entries are

```toml
[deps]
mysql = { lib = "mysql" }

[std]
features = { net = ["tls"] }
```

## Look up a customer over TLS

Pass a fresh TCP stream from `tcp.connect_host(host, 3306)`, a password,
and a `tls.ClientConfig` with the server hostname, trusted DER anchors and
`verify: true`. The client reads the server greeting, requests TLS, verifies
the server using Gyr's P-256 TLS client and logs in. It closes the stream
on connection failure. The caller closes the returned TLS stream.

```gyr
use mysql
use os.socket.tcp
use std.fmt
use std.stream.Stream
use std.tls

async fn lookup<T: Stream>(c: &mut mysql.Client, s: &mut T, buf: &mut [u8], id: u64) -> Result<(), mysql.Error> {
    let _ = await mysql.prepare(c, s, buf, "SELECT name FROM customers WHERE id = ?")?
    let args = [mysql.Param.UInt(id)]
    await mysql.execute(c, s, buf, &args)?
    loop {
        match await mysql.next(c, s, buf)? {
            mysql.Event.Column(_) => {}
            mysql.Event.Row(row) => fmt.println("{}", mysql.get(&row, 0)?.unwrap_or("(unnamed)")),
            mysql.Event.Done(_) => break,
        }
    }
    await mysql.close_statement(c, s)?
    await mysql.terminate(c, s)
}

async fn report(raw: tcp.TcpStream, cfg: &tls.ClientConfig, password: &[u8], id: u64) -> Result<(), mysql.Error> {
    var c = mysql.new()
    var buf: [u8; 8192] = [0; 8192]
    var s = await mysql.connect_tls(&mut c, raw, &mut buf, cfg, "reports", "sales", password)?
    let result = await lookup(&mut c, &mut s, &mut buf, id)
    s.close()
    result
}
```

Pass `""` as the database to skip selecting a schema. The password defaults
to `""`. The [runnable integration client](integration/src/main.gyr) also
shows text queries, transactions, error recovery and binary results.

## Keep several prepared statements open

Use `prepare_statement` for each SQL template. It returns a session-specific
`Statement` with a `params` count. Pass `Some(handle)` to `execute` and
`close_statement`. The client checks the session and slot generation before
writing. A closed handle stays invalid even if the server recycles its ID.

This example alternates writes to two tables. It discards the results with
`drain`, which returns any SQL error. Use `next` instead to read the affected
row count or generated ID.

```gyr
async fn record<T: Stream>(c: &mut mysql.Client, s: &mut T, buf: &mut [u8], ids: &[u64]) -> Result<(), mysql.Error> {
    let update = await mysql.prepare_statement(c, s, buf, "UPDATE customers SET active = 1 WHERE id = ?")?
    let audit = await mysql.prepare_statement(c, s, buf, "INSERT INTO activations(customer_id) VALUES (?)")?
    for id in ids {
        let args = [mysql.Param.UInt(id)]
        await mysql.execute(c, s, buf, &args, Some(update))?
        await mysql.drain(c, s, buf)?
        await mysql.execute(c, s, buf, &args, Some(audit))?
        await mysql.drain(c, s, buf)?
    }
    await mysql.close_statement(c, s, Some(update))?
    await mysql.close_statement(c, s, Some(audit))
}
```

Omit `params` for statements without placeholders by passing
`statement = Some(handle)`. The original `prepare` function still sets one
default statement for calls that omit the handle. It can coexist with any
number of explicit handles within server and memory limits. Closing the
connection releases all remaining statements, including on early return.
Run one command at a time per connection.

## Cache and batch writes

Use `prepare_cached(c, s, buf, sql)` for frequently executed SQL up to
1,024 bytes. The per-session cache evicts the least recently used template.
Its default capacity is 16. Use a consistent `capacity` across calls.
Eviction closes that statement and invalidates outstanding copies of the
handle. Use `prepare_statement` for handles that must stay open. Repeated
executions with up to 21 parameters skip unchanged type descriptors.

For writes, pass a flat array of parameters in row order. Both helpers
return the number of affected rows. Wrap batches in a transaction when
partial success would be a problem.

```gyr
async fn add_customers<T: Stream>(c: &mut mysql.Client, s: &mut T, buf: &mut [u8]) -> Result<u64, mysql.Error> {
    let args = [
        mysql.Param.UInt(10), mysql.Param.Text("Alice"),
        mysql.Param.UInt(11), mysql.Param.Text("Bob"),
    ]
    let stmt = await mysql.prepare_cached(c, s, buf, "INSERT INTO customers(id, name) VALUES (?, ?)")?
    await mysql.execute_many(c, s, buf, stmt, &args)
}
```

- `execute_many` uses [MariaDB bulk execution](https://mariadb.com/docs/server/reference/clientserver-protocol/3-binary-protocol-prepared-statements/com_stmt_bulk_execute)
  for multiple rows with compatible types when the packet fits. Check
  `supports_bulk(c)` for the negotiated capability. On MySQL, or when
  the batch cannot be encoded together, it reuses the prepared statement
  once per row. A server error stops the batch without replaying it.
- `insert_many(c, s, buf, "INSERT INTO customers(id, name) VALUES", 2, &args)`
  generates a single multi-row prepared insert for either server. Supply
  a trusted prefix ending in `VALUES`, a column count and up to 65,535
  parameters. Both the generated SQL and bound request must fit `buf`.
  Only the placeholders and separators are generated.

## Call procedures with multiple results

Pass `multi_results = true` to `connect` or `connect_tls` for text or
prepared `CALL` statements that can return multiple results. This leaves
multi-statement batches disabled. Read through the final `Event.Done`
with `summary.more == false`, or use `drain` to finish the call.
Pooled and reconnected clients retain this setting.

## Send a SQL batch

Pass `multi_statements = true` to `connect_tls` or `connect` at login.
The default is off. A server lacking the requested capabilities produces
`Error.UnsupportedBatch`. Send trusted SQL through `query` in a single
request. The server parses statement boundaries, including quoted
semicolons. Bind user input through individual prepared statements.

```gyr
async fn counts<T: Stream>(c: &mut mysql.Client, s: &mut T, buf: &mut [u8]) -> Result<(), mysql.Error> {
    await mysql.query(c, s, buf, "SELECT COUNT(*) FROM customers; SELECT COUNT(*) FROM activations")?
    loop {
        match await mysql.next(c, s, buf)? {
            mysql.Event.Column(_) => {}
            mysql.Event.Row(row) => fmt.println("{}", mysql.get(&row, 0)?.unwrap()),
            mysql.Event.Done(summary) => {
                if !summary.more { break }
            }
        }
    }
    Ok(())
}
```

Each result ends with `Event.Done`. While `summary.more` is true the
connection remains busy. `drain` can consume all remaining results after any
event. A server error ends the batch and earlier writes can still take
effect. Use explicit transactions when those writes must be atomic.
A prepared SQL template contains one statement. Multiple results from a
prepared procedure call are supported when the server also offers
`CLIENT_PS_MULTI_RESULTS` and batches are enabled.

## Session and results

- Use one client per stream. Send fixed SQL with `query(c, s, buf, sql)`.
  Use `prepare` and `execute` for data supplied by a caller. The server
  counts the `?` placeholders. Bind `Param.Int`, `UInt`, `Float`, `Text`,
  `Blob` and `Null` values. Parameter types may change between executions.
- After each `query` or `execute`, call `next` until the last `Event.Done`
  or an error. A result set emits a `Column` per field, then a `Row` per record.
  `Done` carries `affected_rows`, `last_insert_id`, `warnings` and server
  `status`. Use `run` for SQL whose results you want to discard.
  `in_transaction` reflects the last successful completion.
- `get(&row, index)` uses zero-based indexes. `None` means SQL NULL.
  `Some("")` is an empty value. Copy any column name or value you want
  to retain before reusing the buffer or advancing the client.
- `value(&row, index)` decodes individual fields from text or prepared
  results. Match on `Value.Null`, `Int`, `UInt`, `Float`, `Decimal`,
  `DateTime`, `Time` or `Bytes`. Decimal digits and scale stay exact as a
  borrowed byte slice. Dates and timestamps use calendar components and
  microseconds. TIME carries a sign and can exceed 24 hours.
- Text queries return the server's textual numbers and raw string bytes.
  Prepared results use the binary protocol. Read `Column.kind` and
  `Column.flags` to interpret the bytes. For example, a signed INT
  (kind 3) uses `bytes.get_i32le(value, 0)`. Numeric primitives use
  little-endian bytes, DECIMAL uses text and temporal values omit the
  length prefix. Both result formats accept up to 65,535 columns subject
  to server limits. Each field is indexed during validation, so `get`
  takes constant time even for the last column.
- Size the scratch buffer for the largest outgoing request including its
  four-byte header and the largest incoming logical packet, usually one row.
  The client also holds an 8 KiB read buffer. Column indexes and statement
  slots grow on Gyr data stacks and are reused across rows and commands.
  Memory depends on the widest result and peak open statement count.
  Initialise a fresh local with `var c = mysql.new()` and pass it by reference.
  Gyr prevents copying or reassigning owners of growing arrays.
- `Error.Server` includes the server code, five-byte SQLSTATE and up to 256
  message bytes. A well-formed SQL error ends the command. Check `ready`
  before reusing the session. Close on failed login, interrupted I/O,
  malformed responses or receive overflow. `ping` checks an idle session.
  `terminate` sends QUIT and leaves closing the transport to the caller.

## Cursors and large values

Pass `fetch_size = 128` to `execute` to request a read-only server cursor.
`next` fetches the next group when needed. The same loop works when the
server sends a regular result instead. Finish with `drain` if you stop early.

To upload a large parameter, call `blob_chunk(c, s, buf, stmt, index, chunk)`
for each chunk, with a zero-based index and at least 11 spare bytes in
`buf`. Bind `Param.LongBlob` at that index in the next `execute`. One
parameter can be streamed per execution. Close the statement to abandon
an upload. The server may defer errors until execution.

For downloads, issue a single-column query such as
`SELECT payload FROM items WHERE id = ? LIMIT 1`. Immediately after
`query` or a non-cursor `execute`, call `copy_blob(c, s, buf, sink)` with
a `std.stream.Sink`. The scratch buffer must fit column metadata. The
value can span multiple packets. The result is `Some(byte_count)` or
`None` for SQL NULL or no row. A failed transfer can leave partial data
in the sink. Discard the connection after an I/O failure.

## Transactions, timeouts and reconnects

- `transaction(c, s, buf)`, `commit` and `rollback` manage transactions.
  Within a transaction, use `savepoint(c, s, buf, Savepoint.Create, "step")`
  and the corresponding `Savepoint.Rollback` or `Savepoint.Release`.
- `run_timeout(c, s, buf, sql, 5.s())` covers the request and all results.
  `next_timeout(c, s, buf, 1.s())` bounds one event. A local timeout
  returns `Error.Timeout` and requires closing the stream. Server execution
  may still be in progress.
- To interrupt a running query, pass the target's `connection_id` to
  `cancel(control, control_stream, buf, id)` on a separate authorized
  session on the same server. Wait for cancellation and consume the
  target's response before sending another command.
- At an idle autocommit boundary, `ensure_tcp(c, raw, buf, ep)` or
  `ensure_tls(c, secure, buf, ep, cfg)` consumes the stream, pings it and
  reconnects once on transport failure. Supply an `Endpoint` with host,
  port, user, database and password. Use the returned stream. A reconnect
  loses session variables, temporary tables and prepared handles. The
  helpers refuse active transactions and pending uploads. They never
  retry SQL that might already have reached the server.

## Pooling

`reset(c, s, buf, database)` resets an idle session, rolls back open work,
invalidates prepared statements and selects the requested schema.
The [two-connection example](integration/src/reuse.gyr) shows cancellation,
reconnect, concurrent queries and reuse after a reset.

1. Authenticate each stream, then call `pool(&mut streams, "sales")` on
   the fixed-size array. Call `register(&mut p, i, &mut original, buf)`
   for each stream with its matching client. Registration resets the
   session and transfers it to the pool.
2. With a fresh client, call `acquire(&mut p, &mut c)` for a lease and
   borrowed stream. The pool rotates through idle slots and returns
   `Error.Busy` when none are free. Use one client per active lease.
3. Finish the exchange and call `release(&mut p, lease, &mut c, buf)`.
   A successful reset makes the slot available and the client fresh.
   Failed resets retire the slot. Use `retire(&mut p, lease)` for broken
   connections. Call `close(p)` to return ownership of the stream array,
   then close every stream, including retired ones.

## Binary log streaming

Use a dedicated connection with replication privileges. Start a
[file and position dump](https://mariadb.com/docs/server/reference/clientserver-protocol/replication-protocol/com_binlog_dump)
with `binlog(c, s, buf, file, position, replica_id)`. Supply a unique
nonzero replica ID and a starting position of at least 4. Set
`follow = false` to stop at the current end of the log.

`next_binlog` returns one borrowed v4 event with header fields and raw
bytes, or `None` at end of stream. Size the buffer for one whole event
plus its marker. Use `checksum_ok(&event)` for CRC32 logs and
`rotation(&event, crc32_enabled)` to read the file and position from a
[rotation event](https://mariadb.com/docs/server/reference/clientserver-protocol/replication-protocol/rotate_event).
Copy checkpoint data before advancing. Close the stream when finished.

## Resume by GTID

Use a checkpoint taken with a consistent snapshot of the source. An
empty set requests all available history, which can include schema
events. The source must retain every transaction missing from the set.

- `mysql_gtids()` accepts MySQL UUIDs with inclusive sequence intervals
  such as `aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee:1-90:92`. Ranges are
  coalesced per UUID and tag. [Tagged GTIDs](https://dev.mysql.com/worklog/task/?id=15294)
  such as `aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee:1-90:import:1-12`
  keep independent sequence ranges. Tags are normalized to lowercase.
  The client selects the tagged dump format when the set contains tags
  and decodes MySQL 8.4 event type 42 as `Gtid.Tagged`.
- `mariadb_gtids()` accepts domain-server-sequence positions such as
  `0-1-90,7-22-9`. The client tracks the latest sequence and server in
  each domain and sets the [MariaDB replication session variables](https://mariadb.com/docs/server/reference/clientserver-protocol/replication-protocol/5-replica-registration)
  before requesting the dump.
- `load_gtids(&mut set, saved)` validates a complete text checkpoint
  before replacing the old one. `event_gtid(&event)` reads a transaction
  identifier at the **start** of a group. Advance the checkpoint only
  **after** committing the group. `record_gtid` merges a committed ID and
  `append_gtids` serializes the set into a growing byte array.

## Apply row changes

Use separate authenticated streams for the source and destination.
Configure the source for row logging and GTIDs. Use an InnoDB destination
with a selected database. This example catches up existing tables from a
consistent snapshot, saving progress on the destination. Omit
`follow = false` for continuous replication. See the
[live replication test](replica/src/main.gyr) for rollback and resume.

```gyr
async fn catch_up<R: Stream, W: Stream>(src: &mut mysql.Client, input: &mut R, event_buf: &mut [u8], dst: &mut mysql.Client, output: &mut W, buf: &mut [u8], saved: &[u8]) -> Result<(), mysql.Error> {
    var set = mysql.mysql_gtids()
    mysql.load_gtids(&mut set, saved)?
    let columns = [
        mysql.ReplicaColumn { name: "id", key: true, unsigned: true },
        mysql.ReplicaColumn { name: "name", key: false, unsigned: false },
    ]
    let tables = [mysql.ReplicaTable {
        database: "sales", table: "customers",
        target_database: "reporting", target_table: "customers",
        columns: &columns,
    }]
    var a = mysql.applier()
    a.tables = &tables
    await mysql.open_checkpoint(&mut a, dst, output, buf, "customers", &set)?
    await mysql.binlog_gtid(src, input, event_buf, mysql.checkpoint(&a)?, 42, follow = false)?
    loop {
        let group = await mysql.apply_transaction(&mut a, src, input, event_buf, dst, output, buf)?
        if group.is_none() { break }
    }
    Ok(())
}
```

- List **every source column in source order** with its destination
  name and integer signedness. Mark every part of a non-null primary
  or unique key. The applier quotes identifiers, binds values and
  ignores tables outside the mapping. Keep mappings fixed throughout
  a stream. Use equivalent schemas, character sets and constraints.
  Destination triggers run as for normal SQL writes.
- The applier decodes [table maps](https://mariadb.com/docs/server/reference/clientserver-protocol/replication-protocol/table_map_event)
  and [v1 and v2 row events](https://mariadb.com/docs/server/reference/clientserver-protocol/replication-protocol/rows_event_v1v2-rows_compressed_event_v1).
  It handles full and minimal images, NULLs, integers, floats, exact
  decimals, dates, times, timestamps, character and binary strings,
  BLOBs, BIT, ENUM, SET, JSON and spatial values. A missing key stops
  the transaction. Updates and deletes match the original key.
- [MySQL binary JSON](https://github.com/mysql/mysql-server/blob/8.4/sql-common/json_binary.h)
  is decoded directly into the parameter buffer, including nested
  containers, exact decimals and temporal scalars. `append_binary_json`
  exposes this conversion separately. Nesting is limited to 100 levels.
  MariaDB JSON travels as text. [Geometry](https://dev.mysql.com/doc/refman/8.4/en/gis-data-formats.html)
  is bound as its original SRID and WKB bytes. Use compatible spatial
  reference systems on both servers.
- Inserts use native MariaDB bulk execution or grouped MySQL placeholders.
  Statements are cached when they fit the cache. Batches hold up to
  128 rows of parameters. The source buffer must fit a complete event
  plus its marker. Size the destination buffer for at least one bound
  row, the generated SQL and response metadata.
- Use an idle autocommit destination dedicated to this applier. It sets
  UTC, strict SQL mode and `NO_AUTO_VALUE_ON_ZERO`. CRC32 verification
  defaults to on. For a source with checksums disabled set
  `a.crc32 = false` before reading. Use row-based logging for data writes.
- MySQL [partial JSON updates](https://github.com/mysql/mysql-server/blob/8.4/sql/rpl_record.cc)
  work with full or minimal images. The applier binds paths and values
  to ordered JSON replace, insert, array insert and remove calls in one
  prepared UPDATE per row. The destination must support these functions
  and already contain the same document. No document fetch is needed.
- MySQL [transaction payloads](https://github.com/mysql/mysql-server/blob/8.4/libs/mysql/binlog/event/codecs/binary.cpp)
  support uncompressed and dictionary-free [Zstandard](https://www.rfc-editor.org/rfc/rfc8878.html)
  data in pure Gyr, independent of packet compression. The decoder uses
  the output as its history and reuses a block of literal storage. Set
  `a.max_transaction_bytes` before replay to change the 64 MiB limit on
  unpacked bytes per payload. Embedded events share the outer GTID.
  The final XID or COMMIT must end exactly at the payload boundary.
- `apply_transaction` returns `Some(id)` after a successful group,
  including groups filtered out by the mapping. `None` means clean EOF.
  Corruption, missing rows, affected-row count conflicts, SQL errors
  and interrupted source reads stop replay and trigger rollback when
  the destination is usable. For manual processing, pass consecutive
  events to `apply_event` and call `abort_apply` on a source error.
  Close interrupted connections and use a fresh applier for recovery.

### Durable checkpoints

`open_checkpoint` creates `gyr_mysql_checkpoints` in the destination
session's selected database. It requires CREATE, SELECT, INSERT and UPDATE.
Give each source and mapping a unique channel name of 1–128 bytes.
The initial GTID set seeds a new channel. Existing channels load their
stored position. Keep the same database selected for the whole run.
Use a dedicated destination and exclude checkpoint writes from the
source stream to avoid feedback loops.

The destination commits mapped row changes and checkpoint progress in
one transaction. A revision check rejects stale workers with
`Error.CheckpointConflict`. If a connection fails during commit, reopen
the channel with a fresh applier and resume from `checkpoint(&a)`.
Without `open_checkpoint`, store returned IDs with `record_gtid` and
`append_gtids` yourself. That mode leaves a gap between the database
commit and application checkpoint storage.

### Automatic schema replication

Set `a.schema = true` only for a trusted source. Use a single-statement
destination connection with permissions limited to the intended tables.
For each mapped table, set `columns` to an empty slice to discover
column names, integer signedness and primary keys with `SHOW COLUMNS`.
Discovery is cached until a schema change. Use matching column names
and a non-null primary key. Have the target database in place before
starting. Existing explicit column mappings remain fixed.

The applier translates mapped CREATE, ALTER, RENAME, TRUNCATE and DROP
TABLE statements and CREATE or DROP INDEX. It rewrites foreign key
references, CREATE TABLE LIKE and partition exchanges. Partitioning,
stored and virtual generated columns, multi-table RENAME and multi-table
DROP are supported. Map both sides of each rename and all referenced
objects. Mixing mapped and unmapped targets in one change stops replay.
Use automatic discovery for generated columns. It consumes logged values
and leaves the destination to compute them. In explicit mappings, use
an empty column name with `key = false` for a logged generated column.

To replicate views, procedures and stored functions, also set
`a.programs = true`. Map their names with `ReplicaTable` entries.
The translator removes the source account and uses SQL SECURITY INVOKER.
Grant the caller access to the underlying objects. Use explicit JOINs
and mapped table names. External functions and comments inside definitions
are unsupported. Only enable this for trusted definitions.

#### Dynamic SQL in replicated procedures

Enable all three options on the applier for trusted stored procedures.

```gyr
a.schema = true
a.programs = true
a.dynamic_sql = true
```

The translator maps SQL templates once when installing a procedure.
The destination runs [PREPARE](https://dev.mysql.com/doc/refman/8.4/en/prepare.html),
[EXECUTE ... USING](https://dev.mysql.com/doc/refman/8.4/en/execute.html),
DEALLOCATE or DROP PREPARE, and MariaDB
[EXECUTE IMMEDIATE](https://mariadb.com/docs/server/reference/sql-statements/prepared-statements/execute-immediate)
locally. A call requires no extra client round trips for these operations.
Use a destination that supports the source dialect.

```sql
CREATE PROCEDURE find_row(tab VARCHAR(64), wanted INT)
BEGIN
    SET @q = CONCAT('SELECT id FROM ', tab, ' WHERE id=?');
    SET @id = wanted;
    PREPARE lookup_row FROM @q;
    EXECUTE lookup_row USING @id;
    DEALLOCATE PREPARE lookup_row;
END
```

Map both `find_row` and its possible tables. For a runtime table name
the generated SQL looks up the exact source name in the current database
and emits the quoted destination name. An unknown name makes preparation
fail. Size the command buffer for the expanded mapping. Prefer `?` and
`USING` for data. Simple decimal fragments in value positions are checked
at runtime.

Use a literal, a flat `CONCAT`, or `IF(flag, template1, template2)` with
a parameter or session variable as the flag. Both alternatives are
translated. Each mapped template must contain one SELECT, INSERT INTO,
UPDATE, DELETE FROM, CALL or supported table DDL statement. DDL requires
fixed object names. Use doubled quotes inside literals.

Procedure bodies can use nested blocks, IF/ELSEIF/ELSE, CASE, WHILE,
REPEAT, LOOP, labels, LEAVE, ITERATE, cursors and CONTINUE or EXIT
handlers. The translator follows branches and loop edges at installation
time to find which assignments supply SQL. Ordinary data assignments to
the same variable stay unchanged. By default a source variable must have
an assignment on every path to its use. A prepared handle must originate
in the procedure and be active on every path to EXECUTE or DEALLOCATE.
Use a separate SET statement for each SQL source. Treat handlers as
optional paths and avoid relying on an exception to initialize a handle.
The destination server evaluates conditions and runs the loops.

#### Caller-supplied SQL

For procedures that intentionally accept arbitrary SQL, additionally set
`a.caller_sql = true`. The default is off. This enables procedure arguments
and session variables as SQL sources and allows runtime SQL fragments in
`CONCAT`. For example, map `run_report` and install this procedure on a
compatible destination.

```sql
CREATE PROCEDURE run_report(sql_text TEXT, wanted INT)
BEGIN
    SET @report_sql = sql_text;
    SET @wanted = wanted;
    PREPARE report_stmt FROM @report_sql;
    EXECUTE report_stmt USING @wanted;
    DEALLOCATE PREPARE report_stmt;
END
```

**Only enable this for trusted callers.** SQL supplied at invocation runs
with the invoker's privileges and can access objects outside the replica
mapping. Use destination names in that text. The client never sees those
bytes during replication. Pass one statement that the destination can
prepare. Bind data with `USING` and limit the invoking account's grants.
Fixed templates still go through the mapping checks. The option never
enables multi-statement batches on the replay connection.

The template translator rejects nested dynamic commands, backslash
escapes, and unmapped static references. Leave schema replay off when
schema changes are managed separately.

[MySQL DDL can commit implicitly](https://dev.mysql.com/doc/refman/8.4/en/implicit-commit.html).
With a durable channel the client records the translated SQL and proposed
position before executing DDL. If restart reports `Error.PendingSchema`,
stop the workers and inspect `pending_sql`, `pending_position` and
`revision` for that channel. Verify the destination definition. Call
`resolve_schema(c, s, buf, channel, revision, SchemaOutcome.Applied)`
if the change is already in place or use `SchemaOutcome.Retry` if it
needs to run again. Reopen the channel to resume.

## Authentication and scope

The client supports `mysql_native_password` and
[`caching_sha2_password`](https://dev.mysql.com/doc/dev/mysql-server/8.0.46/page_caching_sha2_authentication_exchanges.html),
plus MariaDB's `client_ed25519` and
[PARSEC](https://mariadb.com/docs/server/reference/plugins/authentication-plugins/authentication-plugin-parsec)
during a plugin switch. PARSEC accepts at most 1,048,576 derivation rounds.
Prefer `connect_tls`. The
plain `connect(&mut c, &mut s, &mut buf, user, database, password)`
borrows a stream and leaves SQL and results unencrypted. It returns
`Error.TlsRequired` if the server requests full SHA-2 authentication.
There is no RSA password fallback. The client requests utf8mb4.
LOCAL INFILE is disabled.

Pass `compress = true` to either connect function to request
[compressed packets](https://mariadb.com/docs/server/reference/clientserver-protocol/0-packet)
using the standard library's zlib codec. Compression is off by default.
An unsupported request returns `Error.Unsupported`. The client reuses
compressed and decompressed frame buffers, which can grow to several
MiB even for a small BLOB scratch buffer. Small packets skip deflation.

## Tests

`build/gyr test --locked lib/mysql/tests` runs in memory. The command
`./test/run.sh mysql` also builds the integration client. On a POSIX host
with server tools installed, it creates a temporary data directory and
starts a private loopback server. Set `MYSQL_BINDIR` to the directory
containing `mariadbd` or `mysqld` to select a version. The live TLS test
uses Gyr’s `tls.pkcs8_pem` to convert the repository’s test key. The MySQL
test logs in over TLS first to populate the SHA-2 authentication cache.
The harness checks MariaDB plugins when installed. Set
`GYR_MYSQL_REUSE=10000` to run 10,000 prepared reads on each of two
concurrent pooled connections. The live test also checks a 601-column
result and a BLOB spanning the 24-bit packet boundary. The 65,535-column
case uses a synthetic wire response to avoid server SQL limits.
Replication tests start with minimal row images. Set
`GYR_MYSQL_ROW_IMAGE=FULL` to exercise full before and after images.
The test logs a 512-row replay time including the destination commit.
MySQL 8.4 and later also exercise partial JSON and compressed transactions.
Both engines exercise schema replay and recovery after an interrupted DDL.

## Performance

Run `build/gyr run --locked bench/mysql` from the repository root.
The [in-memory benchmark](../../bench/mysql/src/main.gyr) replays 1,000
binary rows of 128 integers, verifies the checksum of all 128,000 fields,
then measures 10,000 execute/OK exchanges on a reused statement. Each
workload runs five times and reports elapsed microseconds and stream read
calls. These measurements exclude server execution and network latency.
