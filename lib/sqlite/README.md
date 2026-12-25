# SQLite for Gyr

`lib/sqlite` is an experimental, pure Gyr database engine for local
datasets. The SQL parser, evaluator, B-trees, record codec, transactions
and write-ahead log are implemented in Gyr. Applications use Gyr's host
OS services and need no SQLite library, server or command-line program.

**SQLite compatibility is partial.** Use a dedicated database or a backup
copy. Live coordination with native SQLite is experimental. Close other
connections before working with important files. Use trusted database files
and SQL, and bind application data as parameters.

Add this dependency to a host project.

```toml
[deps]
sqlite = { lib = "sqlite" }
```

Calls run synchronously. Keep a connection and its statements on the same
thread. For slow operations, use a worker with its own connection.
`sqlite.version()` returns the numeric Gyr package version, currently
`1000` for 0.1.0.

## Compatibility

| Area | Implemented | Selected gaps |
|---|---|---|
| Schema | Rowid and `WITHOUT ROWID` tables, `STRICT`, `AUTOINCREMENT`, composite primary and unique keys, virtual and stored generated columns, partial and expression indexes, views, `CREATE TABLE AS`, `ALTER TABLE` add, drop and rename | Some schema migrations |
| Databases | Paged storage on Linux, macOS and Windows, `ATTACH`, `DETACH`, temporary tables, views and triggers, cross-schema joins and writes, multi-file rollback journals, file URIs, shared cache, snapshots and incremental backups | Custom VFS |
| Virtual tables | Spatial indexes, FTS5 with Unicode61, ASCII, Porter and trigram tokenizers, application-defined scans, writable snapshots and transaction callbacks | Custom query planning, advanced FTS5 configurations and geometry callbacks |
| Writes | `INSERT` from values or a query, `UPDATE` with optional `FROM`, tuple assignments, `DELETE`, `RETURNING`, conflict actions, multi-clause UPSERT, recursive `BEFORE` and `AFTER` row triggers, `INSTEAD OF` triggers on views | Some combinations of correlated subqueries, triggers and conflict actions |
| Constraints | Defaults, multiple `CHECK` constraints, `NOT NULL`, uniqueness, schema conflict policies, deferred and composite foreign keys with update and delete actions | Some combinations of triggers and conflict policies, enforcement on databases with existing violations |
| Queries | Multi-table joins including outer, natural and `USING` joins, derived tables, grouping, aggregate ordering and filters, mixed `SELECT` and `VALUES` compounds, scalar and row-valued subqueries, ordinary and recursive CTEs | General recursive queries, cost-based query planning, `EXPLAIN QUERY PLAN` |
| Analytics | Chained named windows, grouped input, ranking, navigation and aggregate windows including median and percentiles, `FILTER`, `ROWS`, `GROUPS`, `RANGE` and `EXCLUDE` | Some expression and aggregate combinations, ordering of ties |
| Expressions | Five storage classes, affinity, `CAST`, `CASE`, row comparisons, `unistr`, `unistr_quote`, `LIKE … ESCAPE`, `GLOB`, `IN`, `BETWEEN`, BINARY, NOCASE and RTRIM, `format`, `printf`, common text, math and date/time functions | Some function semantics, custom collations and loadable extensions |
| JSON | JSON and JSONB constructors, validation flags, common JSON5 input, extraction, `->`, `->>`, type, array length, array and object aggregates, `json_set`, `json_insert`, `json_replace`, `json_remove`, `json_patch`, `json_pretty`, `json_error_position`, array insertion, `json_each`, `json_tree`, `jsonb_each` and `jsonb_tree` | Some JSON5 escapes, binary encodings and correlated table function queries |
| Maintenance | `VACUUM`, `VACUUM INTO`, `PRAGMA incremental_vacuum`, `REINDEX`, `ANALYZE`, table, index, function, PRAGMA and foreign-key metadata, version and storage PRAGMAs, `integrity_check`, `quick_check` and `foreign_key_check` | Complete PRAGMA behavior and diagnostics, STAT4 sampling |

Implemented features can still differ from SQLite in syntax,
type conversion, error behavior or edge cases. Unsupported SQL can fail
during preparation or execution.

- [Correlated subqueries](scalar/tests/correlation.gyr) can reference multiple
  aliases in enclosing queries, including joins, nested SELECTs, compounds
  and WITH clauses. Gyr materializes correlated join tuples. It can evaluate
  subqueries before filtering or LIMIT. Aggregates that reference only outer
  columns can bind to a different query level. Materialization can lose
  declared types and collations.
- The table-valued forms of `json_each`, `json_tree`, `pragma_table_info`,
  `pragma_table_xinfo`, `pragma_index_info`, `pragma_index_xinfo`,
  `pragma_index_list` and `pragma_foreign_key_list` accept constant and
  bound arguments. JSON walks can also use columns from preceding tables,
  including a previous JSON walk. Treat walk IDs as local to that query.
- Window functions can occur in result expressions and `ORDER BY`. Grouping
  and `HAVING` run first. Frame offsets accept bound parameters and constant
  expressions. Use a unique ordering to break ties for `ROWS` frames.
- The in-memory snapshot caches [generated columns](https://sqlite.org/gencol.html).
  Only stored values enter table records. Virtual values are recalculated
  when loading a file. Generated expressions and [index expressions](https://sqlite.org/expridx.html)
  must use supported deterministic functions.
- `INDEXED BY` and `NOT INDEXED` on SELECT sources control index selection.
  Gyr reconstructs the requested index order from the snapshot using the
  file writer's key comparison and row locator. A missing index or an
  index belonging to another table raises an error. For partial indexes,
  Gyr accepts a single source with an exact predicate or matching `AND`
  term. More complex implications may be rejected. Use `ORDER BY` when
  row order matters. In particular, SQLite can choose a covering index
  for a `WITHOUT ROWID` table where Gyr scans the primary key.
- A partial index restricts both uniqueness and stored entries to matching
  rows. UPSERT matches index expressions and predicates by token sequence.
  Extra parentheses or equivalent rewrites can prevent a match.
- Tuple assignments support scalar lists, `VALUES` and `SELECT`. Correlated
  subqueries in `UPDATE` and `DELETE` predicates read the original row.
  Assignments can reference the target and joined `FROM` sources, or the
  existing and `excluded` rows of an UPSERT. Correlated `RETURNING`
  expressions see the inserted or updated row, or the row being deleted.
- `UPDATE FROM` materializes its input before applying changes. A target
  matching multiple source rows is updated once. Avoid depending on the
  choice of source row in this case.
- CTEs may reference later definitions. A recursive CTE can use multiple
  seed and recursive arms. Use the same `UNION` or `UNION ALL` operator
  between all recursive arms. Ordering, limit and offset apply to the queue.
  Views, derived tables and scalar, `EXISTS` and `IN` subqueries
  can contain their own `WITH` clauses. A local CTE shadows the corresponding
  unqualified table name. See the [query tests](scalar/tests/functions.gyr).
- Renaming a table or column updates recognized dependencies. A rename
  can fail when a dependent view or trigger is ambiguous.
- Large inner joins can filter rows and choose a join order before producing
  result tuples. Outer joins and joins with explicit conditions can still hit
  the intermediate row limit. Specify `ORDER BY` when result order matters.
- `ANALYZE` rebuilds `sqlite_stat1` for the main database, a specified
  schema, a table or an explicit index. Use `ANALYZE aux` for an attached
  database. The Gyr planner does not use these statistics to estimate costs.
- The [JSONB codec](https://sqlite.org/jsonb.html) reads and writes SQLite
  blobs. The JSON functions may normalize extended input or re-encode
  binary values. Compare decoded contents when testing interchange.
  `json_valid(x)` requires strict JSON text. Flags 2, 4 and 8 enable
  relaxed text, superficial JSONB checks and deep JSONB checks respectively.
  JSON5 input accepts Unicode space separators, escaped unquoted keys,
  comments between keys and colons, and continued strings. `jsonb(blob)`
  can preserve an existing binary encoding after inspecting just the
  outer header. Use `json_valid(blob,8)` to check the contents.
- `PRAGMA compile_options`, `sqlite_compileoption_get(i)` and
  `sqlite_compileoption_used(name)` report Gyr's features and limits.
  The list uses zero-based indexes. Option names are case-insensitive
  and can include the `SQLITE_` prefix or an exact value. The optional
  `unknown()` function returns NULL. `sqlite_log()` returns NULL with
  no output because the engine has no application error logger.
- The integrity PRAGMAs check the current snapshot. The paged engine
  validates files up to 1 MiB at open and checks larger files as it reads
  them. Use `PRAGMA integrity_check` to check the whole database.
- On paged files, `PRAGMA cache_size` sets the target size in pages
  (positive) or KiB (negative), clamped to 64 through 1,048,576 pages.
  Zero restores the 8 MiB target. The image engine treats it as a
  suggestion. Connections using the same shared cache see the same setting.
  `PRAGMA default_cache_size` also updates the persistent suggestion in
  the file header. A rollback restores the header while the local setting
  persists. Materialized tables still use the limits below.

## Filenames and snapshots

`open` and `with_open` recognize [file URIs](https://sqlite.org/uri.html)
by default. The same choice applies to `ATTACH` and `VACUUM INTO`. Pass
`uri = false` for a literal filename starting with `file:`. Bind filenames
as parameters and disable URI interpretation for untrusted paths.

- Use `file:my%20data.db?mode=ro` for read-only access. The other modes
  are `rw`, `rwc` and `memory`. A URI cannot increase the permissions
  requested by the caller. A literal `+` stays a plus sign.
- Use an empty authority or `localhost`. Gyr supports `cache=private`,
  the platform VFS name and Unix `modeof` permissions. It rejects
  `nolock=1`, unsupported VFS names and decoded NUL bytes.
- **Use `immutable=1` only for an unchanging, fully checkpointed file.**
  Gyr reads the main file once without locks, recovery or WAL processing.
  A live database can yield stale or inconsistent results.

Use `file:editor?mode=memory&cache=shared` for a named memory database.
Connections in one Gyr process can share it across worker threads. Keep each
connection on its own thread. The final connection or statement releases
the database. Ordinary `:memory:` connections remain private.

For files, `cache=shared` coordinates Gyr connections using the canonical
path. It allows a single writer. Conflicting reads and writes can return
`SQLITE_LOCKED_SHAREDCACHE` (262). `PRAGMA read_uncommitted=ON` permits
dirty reads within this group. A schema write still blocks access.
The [implementation](src/shared_cache.gyr) copies committed or staged
images. Views, triggers, attached imports and virtual tables can take wider
locks than native SQLite. The registry coordinates Gyr connections only.
See the [shared-cache tests](attach/tests/shared.gyr).

```gyr
var image: [u8; >..<] = []
sqlite.serialize(&mut db, &mut image)?
var snapshot = sqlite.deserialize(&image, readonly = true)?
sqlite.close(snapshot)?
```

`serialize` replaces the buffer with a standalone image, including changes
visible inside the current transaction. An unused database yields an empty
buffer. Gyr folds the visible WAL into the image.
`deserialize` copies the data into a private in-memory database. Supply a
complete image because the decoder has no sidecar files to consult.

`backup(&mut source, &mut destination)` **replaces the destination database**
using its normal commit protocol. The destination must be writable and
idle, with no prepared statements or transaction. Finish any writes on the
source first. A WAL destination must have the same page size as the source.
Both schema arguments default to `"main"`. Pass `source_schema` and
`destination_schema` to copy an attachment, or `schema` to serialize one.
The temporary schema and connection-local modules are excluded. Between
two paged databases, Gyr stages pages in a temporary file beside the
destination. Other combinations require a complete image in memory.
See the [backup tests](attach/tests/backup.gyr).

For a cancellable backup, call `backup_init` with the same arguments.
Pass the returned owner to `backup_step(&mut job, pages)`. A positive
count copies up to that many pages, zero checks the size and a negative
count copies the remainder. `Ok(true)` means the replacement has committed.
Use `backup_pagecount(&job)` and `backup_remaining(&job)` to check progress.
Between steps, a changed source image restarts the transfer. Always consume
the owner with `backup_finish(job)`, including after errors. Finishing
early discards the partial copy. The final step publishes the destination.

## Attached databases

Use a bound filename to copy rows from the main database into an archive.

```gyr
sqlite.execute(&mut db, "ATTACH DATABASE ? AS archive", &[sqlite.Value.Text(path)])?
sqlite.exec(&mut db, "CREATE TABLE IF NOT EXISTS archive.cursors(path TEXT PRIMARY KEY, line INTEGER NOT NULL)")?
sqlite.exec(&mut db, "INSERT OR REPLACE INTO archive.cursors SELECT path, line FROM main.cursors")?
sqlite.exec(&mut db, "DETACH DATABASE archive")?
```

All files must use the same encoding. The connection rejects duplicate
canonical paths. Use `PRAGMA database_list`, `pragma_database_list()`,
`pragma_table_list()` or `pragma_collation_list()` to inspect the connection.
The temporary schema is private to the connection. A temporary view can
join ordinary tables and views across schemas. Names are resolved again
when the view is read, including after `DETACH` and `ATTACH`. Persistent
views can reference only their own database. Transactions and savepoints
can combine changes to memory and persistent schemas.

A [TEMP trigger](attach/tests/triggers.gyr) can target a table or view
in another schema. Qualify the target in its declaration, for example
`CREATE TEMP TRIGGER log AFTER INSERT ON main.item BEGIN INSERT INTO history VALUES(new.id); END`.
The trigger and its calling statement share a transaction across schemas.
Detaching and reusing a schema name does not bind an existing trigger to
the replacement database. Persistent triggers stay in their own schema.

On Linux, macOS and Windows, one transaction can update multiple local files
in rollback mode. Gyr locks all participants and records a shared
[super-journal](https://sqlite.org/atomiccommit.html#multi_file_commit).
Removing that file commits the group. Recovery uses its presence to
decide whether to restore the original pages, including when a database
was initially empty. Keep the files at their original absolute paths.
The super-journal pathname must fit in 511 bytes. Windows group commits
require absolute paths with a drive letter.

Transactions can also update several WAL files or mix rollback and WAL
databases. Gyr locks the participants and checks their snapshots before
publication. As in [SQLite](https://sqlite.org/lang_attach.html), each WAL
file commits independently. A crash or I/O error can leave some files
updated and others unchanged. Use rollback mode for all participants if
a group must commit atomically.

An unqualified `PRAGMA journal_mode=WAL` or `PRAGMA journal_mode=DELETE`
applies to all attached files. Use `PRAGMA main.journal_mode=WAL` to
change just the main database. An unqualified `PRAGMA wal_checkpoint`
attempts a checkpoint on every file and reports the main file's counts.

## Spatial virtual tables

```sql
CREATE VIRTUAL TABLE geo USING rtree(id,minX,maxX,minY,maxY,+label TEXT);
INSERT INTO geo VALUES(1,2,7,3,9,'park');
SELECT label FROM geo WHERE minX<=5 AND maxX>=5 AND minY<=8 AND maxY>=8;
SELECT rtreecheck('geo');
```

Use one to five pairs of coordinates. `rtree` uses single-precision bounds
and `rtree_i32` uses signed 32-bit integers. The three SQLite shadow
tables count toward the table and row limits. Gyr materializes rows for
scans, rebuilds the tree on write and refuses direct shadow table writes.

## Full-text search

```sql
CREATE VIRTUAL TABLE docs USING fts5(title, body, path UNINDEXED);
INSERT INTO docs VALUES('Notebook', 'blue house on a hill', 'notes.gyr');
SELECT path, highlight(docs, 1, '[', ']')
FROM docs WHERE docs MATCH 'body:"blue house" OR hill*' ORDER BY rank;
```

The [FTS5](https://sqlite.org/fts5.html) implementation supports Unicode61
(with `remove_diacritics` 0, 1 or 2), ASCII and trigram tokenizers. Unicode61
and ASCII accept `tokenchars` and `separators`, for example
`tokenize="unicode61 tokenchars '-_'"`. Trigram accepts `case_sensitive`
or `remove_diacritics`. Enabling both together is an error. Use
`tokenize='porter'` for English stemming or specify an underlying
tokenizer such as `tokenize='porter ascii'`. Search supports
phrase, prefix, column, anchor, Boolean and `NEAR` queries. The option
`prefix='2 3'` adds two prefix indexes. A table can have up to 31.
Use the two-argument `fts5vocab` module in `row`, `col` or `instance` mode for vocabulary queries.
The index uses SQLite shadow tables. Gyr scans
materialized content for matches. Complex
`bm25` scores and `snippet` selection can differ. The engine limits each table to 63
columns, a query to 64 phrases and a rebuild to 262,144 tokens including
prefix entries.

- Internal-content tables support `detail=full`, `column` or `none` and
  `columnsize=0` or `1`. Reduced detail limits positional queries.
- For external content, set `content` to an ordinary table in the same
  schema and `content_rowid` to its integer identifier. Keep document
  sizes enabled. Use `rebuild` for preexisting rows and keep the index
  synchronized with the source using triggers.
- Use `content=''` for a contentless index. Reading a user column returns
  NULL. Set `contentless_delete=1` for ordinary deletes and updates of
  all columns. Contentless indexes require full detail and document sizes.
- Run `INSERT INTO docs(docs) VALUES('integrity-check')` to validate the
  index, including posting lists spanning multiple pages. For external
  content, use `INSERT INTO docs(docs,rank) VALUES('integrity-check',1)`
  to compare against the source table.
- Gyr reads partially merged segments, contentless-delete tombstones and
  format 5 secure-delete indexes. Integrity checks validate doclist seek
  indexes against untrimmed postings. Validation is limited for trimmed
  segments and secure-delete data. Gyr does not generate optional seek indexes.
- Insert-only statements on internal and contentless indexes append new
  level-zero segments. The `merge` command limits output leaf writes,
  retaining progress across reopens. Positive ranks respect `usermerge`.
  A negative rank starts an optimization. Inputs are decoded in memory.
  Replacements, deletes and external-content writes still rebuild indexes.
  Automatic merge timing and level promotion can differ from SQLite.
  See the [FTS5 tests](fts/tests).

## Application-defined virtual tables

```gyr
use sqlite
use sqlite.{Database, Error, Value, VirtualColumn, VirtualTable}

fn install(db: &mut Database) -> Result<(), Error> {
    let columns = [VirtualColumn { name: "weight", declared: "INTEGER" }]
    sqlite.register_module(db, "samples", &columns, fn(v: &mut VirtualTable) -> Result<(), Error> {
        sqlite.virtual_row(v, 42, &[Value.Integer(5)])
    })
}
```

Query the connection-local snapshot with `SELECT rowid, weight FROM samples`
or persist a declaration with `CREATE VIRTUAL TABLE readings USING samples`.
Register the module on each new connection. Use `unregister_module` to
remove it. `PRAGMA module_list` lists the available modules.

Pass `writable = true` to `register_module` to enable `INSERT`, `REPLACE`,
`UPDATE` and `DELETE`. All aliases of that module share a connection-local
snapshot. Transactions and savepoints include this snapshot. Only the
declaration is stored in the database file.

For optional validation, execute a prepared write using `step_with_modules`.
Inspect `module_operation`, `module_old_rowid`, `module_new_rowid`,
`module_previous` and `module_argument` for each change. An error rejects
the statement. Keep validators free of external side effects because
Gyr cannot undo them on rollback. Regular `step` and `exec` apply the
write without a validator. See the [write tests](virtual/tests/writes.gyr).

`module_transaction(&mut db, body, change, phase, finish)` coordinates
external data with a writable module. Start a private application
transaction on `ModulePhase.Begin`. After a successful SQL body, Gyr
replays row changes and savepoint events in order and calls `ModulePhase.Sync`.
Returning an error rejects the transaction. Once Begin succeeds, the
infallible finish callback receives `ModuleOutcome.Commit` or
`ModuleOutcome.Rollback` after the database outcome is known. Stage any
external writes until this notification. A crash can still separate the
database commit from the external action. The scope owns transaction
control and permits nested savepoints. The event journal uses the row
and payload limits below. See the [transaction tests](virtual/tests/module_transaction.gyr).

For live data, use `declare_module` and supply the scan callback to
`step_with_modules` when consuming the prepared statement. Read the
source name with `module_name` or `virtual_name`, the raw declaration with
`module_declaration`, and bound arguments with `module_argument_count`
and `module_argument`. See the [callback tests](virtual/tests/modules.gyr).
Gyr callbacks are scoped to a call. Scans are read-only and cannot
reenter the same connection. Correlated module arguments are unsupported.

For a single-source SELECT, use `module_constraint_count`, `module_constraint`
and `module_rhs` to inspect comparisons and bound values after affinity.
Column numbers start at zero and `-1` denotes rowid. `module_order_count`
and `module_order` describe sort direction, collation and NULL placement.
`module_matches` and `module_compare_order` apply these rules to candidate
rows. When `module_row_limit` returns a count, a scan may stop after that
many **matching rows in the requested order**, including rows skipped by
OFFSET. Otherwise it must supply every possible match. SQL rechecks the
full filter, ordering and limit. See the [scan examples](virtual/tests/module_plan.gyr).

## Resource limits

On Linux, macOS and Windows, ordinary files use a [page cache](src/pager.gyr).
Reads fetch B-tree pages on demand. A write updates the affected pages
of a table and its indexes. Dirty pages evicted from the cache and large
savepoint logs spill to temporary files beside the database. Batch related
writes in a transaction to amortize the cost of syncing the journal.

Single-table scans can use a rowid, primary key or secondary index.
Simple aggregates can process more rows than fit in a result. For a large
message stream, index `(stream, id)` and read successive batches with
`WHERE stream=? AND id>? ORDER BY id LIMIT 100`. A sort without a matching
index may need every matching row before applying the limit. Joins, some
subqueries, and writes with triggers or `UPDATE FROM` can materialize whole
tables. These operations can return `Error.TooLarge` even on a paged file.

In-memory databases, immutable files, shared caches, auto-vacuum
files and databases with virtual tables use the image engine. Attaching
databases, creating temporary or virtual tables and registering modules
can also switch a connection to this engine. Switching requires the
database to fit in memory and can fail in an active transaction. Image
writes clone the current store and rebuild its trees. Connections and
statements reserve separate memory mappings. On Linux and macOS these
reservations consume physical memory as pages are touched. Windows commits
the mappings up front, so the Windows pager limits the number of pages
to keep its page maps and undo records near 33 MiB per database.

| Resource | Current limit |
|---|---|
| Tables, columns per result, views, triggers | 64 each |
| Nested savepoints | 32 |
| Declared columns plus computed index terms per table | 64 combined |
| Foreign-key fields per table, checks per table, UPSERT clauses per statement | 64 each |
| Explicit indexes and sources per join | 64 each |
| Materialized rows, result rows and intermediate join pairs | 131,072 each on Linux and macOS, 32,768 each on Windows |
| Payload storage per store and per statement, including temporary values | 128 MiB on Linux and macOS, 32 MiB on Windows |
| Paged file | 16,777,216 pages on Linux and macOS, 1,048,576 on Windows (64 GiB and 4 GiB respectively at 4 KiB per page) |
| Image file and serialized snapshot | 128 MiB, subject to the in-memory limits |
| SQL tokens and parameter slots | 65,536 tokens and 32,766 slots per statement |
| Grouping, partitioning and sorting | 16 terms each |
| Compound query terms | 500 |
| Nested WITH clauses | 10 |
| Enclosing subquery levels | 8 |
| Window functions | 64 per SELECT arm |
| Attached databases | 10 plus temp, schema names up to 256 bytes |
| Scalar arguments and captured subqueries | 1,000 arguments and 16 subqueries |
| JSON parsing | 64 levels and up to 1,048,576 node slots |
| Nested trigger and foreign-key actions | Eight levels combined |

## Files and durability

The codec reads and writes a subset of the
[SQLite 3 file format](https://sqlite.org/fileformat2.html). It supports
table and index B-trees, overflow pages, UTF-8, UTF-16LE and UTF-16BE, and
pointer maps for full and incremental auto-vacuum. Existing files retain
their page size. New files default to 4,096 bytes. Set `PRAGMA page_size`
to a power of two from 512 to 65,536 before the first write or before
`VACUUM` on a rollback-mode file. Gyr preserves the length of zero-filled
reserved page trailers. Nonzero trailer data and unsupported schemas can
prevent opening a file.

- The image engine serializes writers with an advisory lock on `PATH-gyr-lock`.
  Use one canonical filename on a local filesystem. Avoid hard links.
  Linux, macOS and Windows use SQLite's rollback-mode lock bytes. Windows
  locks the shared range for reads and the full lock range at publication.
  This does not provide complete [SQLite locking](https://sqlite.org/lockingv3.html).
- In `delete` mode, a rewrite of an existing database saves the old pages
  in `PATH-journal`, syncs the journal, writes and syncs the main file,
  and removes the journal to commit. A writable open can restore validated
  single-database journal segments, including cache spills. A read-only
  open refuses recovery. Existing files retain their inode when switching
  journal modes. The image engine creates files by atomic replacement.
- In `wal` mode the paged engine appends changed pages to the log.
  Without a live shared index, the image engine publishes a complete
  checksummed `-wal` generation under an exclusive database lock. Readers
  apply the last valid commit and ignore incomplete trailing frames.
  Checkpointing syncs the main file before removing the WAL.
- Linux, macOS and Windows can join a native connection's little-endian
  [SQLite WAL-index](https://sqlite.org/walformat.html) (version 3007000).
  Gyr takes read locks on the committed snapshot. A writer holds
  the WAL write lock, appends frames and updates both
  index headers. A writable connection can retire an abandoned index
  under the exclusive dead-man switch lock. Read-only opens refuse stale
  mappings. Windows uses byte-range locks and shared file mappings.
- A paged checkpoint can backfill up to the oldest active snapshot.
  A shared image checkpoint requires all reader slots and can report busy.
  `PASSIVE`, `FULL` and `RESTART` backfill the main file and leave the
  shared log in place. `TRUNCATE` resets it. `NOOP` reports the number of
  committed and backfilled frames without requesting a checkpoint.
- `PRAGMA wal_autocheckpoint` defaults to 1,000 frames per connection and
  applies to attached files as well. Set it to zero to disable automatic
  checkpointing. At or above the threshold, Gyr tries a nonblocking
  checkpoint after a WAL commit. Private image WAL generations contain the whole
  image, so they reach this threshold based on the image size. Shared
  generations accumulate frames. A busy reader can defer the checkpoint.
- Before moving or copying a WAL database, stop other users, call
  `sqlite.checkpoint(&mut db)` outside a transaction on a writable
  connection and close it. The call returns the number of frames processed.
  Closing alone can leave committed data in the WAL. Never delete sidecars
  manually.
- To export a compact snapshot, run `VACUUM INTO ?` with a bound path to a
  new or empty regular file. Check for success before using the output.
  The source stays unchanged. In `NONE` and `INCREMENTAL` modes the writer keeps unused
  pages on a freelist. Page placement and counts can differ from SQLite.
- In `INCREMENTAL` mode, `PRAGMA incremental_vacuum(N)` removes up to
  `N` free pages plus any pointer-map pages they no longer need. Omit
  `N` or use zero to reclaim all free pages. The statement returns one
  zero-column row per reclaimed free page. Gyr applies the requested
  change at the first step, so finalizing early does not limit reclamation.
  See the [vacuum tests](attach/tests/vacuum.gyr).
- Power-loss guarantees, recovery under I/O failures and cross-process
  concurrency have not been validated to SQLite's standards. Keep independent
  backups. Avoid using the package for the sole copy of important data.

## Save and restore editor state

The [editor example](../../examples/sqlite/src/main.gyr) updates a file's
cursor position and lists the saved positions. Try these commands from the
repository root with a scratch database. The example uses UPSERT
syntax.

```sh
build/gyr run examples/sqlite -- build/editor.db main.gyr 27
build/gyr run examples/sqlite -- build/editor.db notes.txt 5
build/gyr run examples/sqlite -- build/editor.db main.gyr 40
```

For short operations, let `with_open` close the database and `each`
finalize the query. Both clean up on `Ok` and `Err`, including errors
propagated by `?` from the callback.

```gyr
use sqlite
use sqlite.{Database, Error, Statement, Value}
use std.fmt

fn show(row: &Statement) -> Result<(), Error> {
    let path = sqlite.text(row, 0)?
    let line = sqlite.integer(row, 1)?
    fmt.println("{}:{}", path, line)
    Ok(())
}

fn recent(path: &[u8], minimum: i64) -> Result<(), Error> {
    sqlite.with_open(path, fn(db: &mut Database) -> Result<(), Error> {
        sqlite.each(db, "SELECT path, line FROM cursors WHERE line >= ? ORDER BY path", &[Value.Integer(minimum)], show)
    }, mode = sqlite.Mode.ReadOnly)
}
```

## Connections and execution

- `open(path)` requests read/write access and creates missing files.
  Pass `mode = sqlite.Mode.ReadWrite` to open an existing file or
  `mode = sqlite.Mode.ReadOnly` to forbid writes.
  `readonly(&db)` reports the connection mode. `memory()`, `open(":memory:")`
  and `open("")` create private in-memory databases.
- `exec(&mut db, sql)` executes a trusted script and discards results.
  Execution stops at the first error. Earlier statements can persist.
  Wrap the script in a transaction when it must succeed as a unit.
- `execute(&mut db, sql, params)` runs one statement without result columns.
  `query(&mut db, sql, params)` returns a bound statement ready to step.
  Both default to no parameters. For `SELECT`, `RETURNING` and queries
  such as `PRAGMA journal_mode=WAL`, use `query` or `each` to read rows.
  These single-statement APIs reject empty SQL and trailing statements.
  SQL errors can surface during preparation or the first step.
- `changes(&db)` and `total_changes(&db)` expose the connection's 32-bit
  change counters. `last_insert_rowid(&db)` returns its signed 64-bit row ID.
- `Database` and `Statement` are affine. Consume each explicit owner with
  `close(db)` or `finalize(stmt)`, including on error paths. A statement
  retains its connection until finalized. Releasing the last owner rolls
  back uncommitted changes.

## Binding and reusing a statement

```gyr
var stmt = sqlite.prepare(&mut db, "INSERT INTO events(label, amount) VALUES(:label, ?)").unwrap()
sqlite.bind_named(&mut stmt, ":label", Value.Text("open")).unwrap()
for i in 0..10 {
    sqlite.bind(&mut stmt, 2, Value.Integer(i as i64)).unwrap()
    assert(!sqlite.step(&mut stmt).unwrap())
    sqlite.reset(&mut stmt).unwrap()
}
sqlite.finalize(stmt).unwrap()
```

**Parameters start at 1.** Use `bind` for one slot, `bind_named` for
a name including its prefix, or `bind_all` for a complete slice.
`parameter_count` is the largest index, so `?5` alone takes five slots.
`parameter_name` returns `None` for anonymous slots. `parameter_index`
looks up the exact spelling. Repeated names use one slot. Unbound slots
in a manually prepared statement read as NULL. The convenience functions
require exactly one value per slot.

| Input | Storage class | Read a column |
|---|---|---|
| `Value.Null` | NULL | `is_null` |
| `Value.Integer(i64)` | INTEGER | `integer` |
| `Value.Real(f64)` | REAL | `real` |
| `Value.Text(bytes)` | TEXT | `text` |
| `Value.Blob(bytes)` or `Value.ZeroBlob(n)` | BLOB | `blob` |

The statement copies bound text and blobs. Empty text and empty blobs are
distinct from NULL. Paths, SQL and bound text require UTF-8. Paths and SQL
reject embedded NUL. Use blobs for arbitrary bytes.

**Columns start at 0.** `step(&mut stmt)` returns `Ok(true)` for a row,
`Ok(false)` when done, or `Err` on failure. The first step runs the entire
query and stores the result in the statement. Subsequent steps visit that
snapshot. Inspect `column_count` or `column_index` (first exact match) for
metadata. `column_name(&stmt, index, &mut out)` appends the name to a
growing byte array. During a row, `kind` returns the storage class.
Getters enforce that class. Use an explicit SQL `CAST` for conversion.

Text, blobs and parameter names are borrowed byte views. Copy data needed
beyond the next step, reset or finalization. Gyr checks these lifetimes.
`reset` permits another execution and keeps bindings even when it reports
the previous execution error. Call `clear_bindings` after reset to restore
all slots to NULL. Check the results of both stepping and finalizing.

## Transactions and diagnostics

`transaction(&mut db, body)` starts a deferred transaction, commits on
`Ok(())`, and attempts rollback on a body or commit error. The original
error wins. Leave transaction control to the helper. For explicit control
use `begin`, `commit`, `rollback` and `autocommit`. Both `transaction` and
`begin` also accept `mode = sqlite.Transaction.Immediate` or `Exclusive`.

Deferred transactions pin a snapshot on first access and acquire the writer
lock on first write. A WAL reader can report a stale snapshot if it tries to
write after another connection commits. Immediate and exclusive transactions
acquire the writer lock at begin. On paged rollback databases,
exclusive mode also locks out readers. A busy commit leaves the transaction
open for retry or rollback.
Use `SAVEPOINT`, `ROLLBACK TO` and `RELEASE` for nested work. Set
`busy_timeout(&mut db, ms)` to limit lock waits in milliseconds. Zero
disables waiting. Foreign keys default to off. Use `PRAGMA foreign_keys=ON`
outside a transaction to enable enforcement. Any NULL in a composite
child key exempts that row from its reference. Set `PRAGMA recursive_triggers=ON`
to permit reentry and run delete triggers for replacements. With
`PRAGMA ignore_check_constraints=ON`, writes and integrity checks skip
`CHECK` expressions. Both options default to off.

Compare `PRAGMA data_version` on the same connection to detect another
connection’s commits. Local changes leave this counter alone. Values on
different connections are independent.

Match `Error.Sqlite(info)` for an engine failure. `info.code` and
`info.extended` use a subset of SQLite's primary and extended
[result codes](https://www.sqlite.org/rescode.html). The diagnostic
`&info.message[0..info.len]` holds up to 256 bytes captured before cleanup.
Other errors distinguish invalid input, length limits, empty or multiple
statements, parameter count, index, state, type mismatch and unexpected
result columns.

## Verification

Run `./test/run.sh sqlite test/sqlite` for the package tests, compile-time
lifetime check, editor example and cross-builds for macOS arm64, Linux
arm64 and x86-64, and Windows x86-64. The test script checks for native
SQLite imports. When the `sqlite3` CLI is available, the script also uses
it as an independent reference for SQL results, file interchange, WAL
recovery, attached files, RTree, FTS5, JSONB, statistics and integrity
checks. Some comparisons require a recent CLI with the relevant SQL
functions enabled.

All 164 built-in entries in `PRAGMA function_list` matched the local macOS
SQLite 3.54.0 CLI for name, kind, encoding, arity and flags. This compares
metadata only. Function results and error behavior can still differ.

The [binary JSON sweep](../../test/sqlite/json.sh) compares superficial
and deep validation against native SQLite for every single byte and
every tag with a one-byte payload. With `SQLITE_EXTENDED=1` it covers all
65,792 one- and two-byte inputs. Both checks matched on all inputs with
the macOS CLI. This test exercises headers and short payloads. Longer
records, particularly nested containers, have separate targeted tests.

With `SQLITE_EXTENDED=1`, the [page reuse tests](../../test/sqlite/freelist.sh)
alternate writes by SQLite and Gyr on the same files. All 96 configurations
passed on macOS, covering both creators, eight page sizes, three auto-vacuum
modes and both rollback and WAL journals. The extended [SQL comparisons](../../test/sqlite/functions.sh)
also exercise 72 scan configurations across UTF-8, UTF-16LE and UTF-16BE,
including expression indexes and `WITHOUT ROWID` tables.

The [live WAL tests](../../test/sqlite/live.sh) cover overlapping readers
and writers, multi-block indexes, checkpoint contention, truncation and
restart on Linux, macOS and Windows. A [Windows peer test](../../test/sqlite/winwal.gyr)
also runs without the CLI.

The [Rift workload](../../test/sqlite/rift.gyr) combines 39 application,
cluster, extension and Raft tables in a temporary database. It replays
[192 SQL requests](../../test/sqlite/rift-queries.sql) with sample values
and compares their rows against the SQLite CLI when version 3.39 or later
is installed. Both ordinary and release builds migrate a v1 instance
database, inspect each table's keys and columns, and test exclusive
extension-store access. The test retries a busy commit, writes 20 MiB
in a single WAL transaction and changes the source from a second
connection during an incremental backup. It verifies the copy and the
reopened source. These fixtures run independently of the Rust application.
They cover SQL operations. SQLite's native session extension and its
binary changeset format are outside this package.

The [interchange tests](../../test/sqlite/run.sh) also edit and reopen a
150,000-row indexed stream with over 128 MiB of payloads on Linux and
macOS. Run `sh bench/sqlite/run.sh build/gyr 1000 100000` there to compare
the release build against the system SQLite library. The benchmark
requires a C compiler and SQLite headers and runs in a temporary directory.

A separate interoperability test with the system SQLite 3.53.4 library held a
native read snapshot while Gyr committed a 2.2 MB blob, checked that the
reader kept its snapshot, then backfilled 4,336 frames and verified the
database with native `integrity_check`. Another test held a native snapshot
across a Gyr transaction that updated two attached WAL databases. The
reader saw both old values until it committed, then saw both new values.
Both native integrity checks passed.

For the optional SQL comparison on macOS or Linux, set `SQLITE_LOGIC_DIR`
to an absolute directory containing `select1.test` through `select5.test`
from [sqllogictest](https://github.com/gregrahn/sqllogictest/tree/master/test).
The [runner](../../test/sqlite/logic.sh) compares all 8,884 queries directly
with the local SQLite CLI using each record's sorting rules. It executes
SQL from those files, so only use trusted copies.

On Linux and macOS, the [durability tests](../../test/sqlite/durability.sh)
instrument a temporary copy of the package. They interrupt the paged
engine during journal publication, page writes, WAL commit and checkpoint
backfill. For the image engine, they exit processes at commit
and checkpoint boundaries, interrupt partial writes and inject write errors.
Gyr and, when installed, SQLite independently recover interrupted
transactions. Cases include failures between updates to attached databases
by explicit transactions and cross-schema TEMP triggers, interrupted
backups from an uncheckpointed WAL source, exits on either side of the
super-journal deletion and interruptions while a native connection holds
a live WAL index. Tests also interrupt incremental vacuum during truncation
and check that a failed automatic checkpoint preserves its committed WAL.
Mixed-mode tests interrupt a commit after the first WAL becomes durable.
The test also drops, reorders and tears sectors before sync, simulates
failed syncs and interrupts a rollback during recovery. Increase the number
of deterministic seeds per page size and sweep each 512-byte sector across
all eight page sizes with

```sh
SQLITE_POWER_TRIALS=512 SQLITE_EXTENDED=1 ./test/run.sh sqlite
```

These simulations cannot establish physical power-loss behavior or full conformance.
They cover a subset of
the scenarios described in [SQLite’s test suite](https://sqlite.org/testing.html).
