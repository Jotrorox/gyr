# PostgreSQL reports in Gyr

`postgres` is a Tier 3 asynchronous [PostgreSQL 3.0 protocol](https://www.postgresql.org/docs/current/protocol-flow.html)
client over `std.stream.Stream`. It binds text parameters and streams result
rows through a caller-owned buffer. It needs no libpq installation.

Add the library and enable the standard library's TLS and HMAC functions
in the application manifest.

```toml
[deps]
postgres = { lib = "postgres" }

[std]
features = { net = ["tls"] }
```

## Run a report

Call this function with a connected, authenticated TLS stream, then close
the stream on either success or failure. The query counts orders per region
since the supplied date. PostgreSQL infers parameter types from the SQL,
so use explicit casts where necessary.

```gyr
use postgres
use std.fmt
use std.stream.Stream

async fn report<T: Stream>(s: &mut T, password: &[u8], since: &[u8]) -> Result<(), postgres.Error> {
    var c = postgres.new()
    var buf: [u8; 8192] = [0; 8192]
    await postgres.connect(&mut c, s, &mut buf, "reports", "sales", password)?
    let args: [Option<&[u8]>; 1] = [Some(since)]
    let sql = "SELECT region, count(*) FROM orders WHERE placed >= $1::date GROUP BY region"
    await postgres.query(&mut c, s, &mut buf, sql, &args)?
    loop {
        match await postgres.next(&mut c, s, &mut buf)? {
            postgres.Event.Row(row) => {
                let name = postgres.get(&row, 0)?.unwrap_or("(unknown)")
                let count = postgres.get(&row, 1)?.unwrap()
                fmt.println("{} {}", name, count)
            }
            postgres.Event.Ready => break,
            _ => {}
        }
    }
    await postgres.terminate(&mut c, s)
}
```

The [integration project](integration/src/main.gyr) demonstrates TCP, TLS,
parameterized aggregation, cancellation, pooled session reuse and recovery
after a server error.

## Transport and authentication

- The caller owns the stream throughout the session. Use one client per
  stream. On a new TCP connection, call `postgres.request_tls(&mut tcp)`
  and require success before passing that socket into
  `tls.connect(tcp, &cfg)` for X25519 or `tls.connect_p256(tcp, &cfg)` for
  servers configured for prime256v1. To also offer TLS 1.2, use
  `tls.connect(tcp, &cfg, "", None, true)`. Replace `None` with
  `Some(id)` for a [client certificate](../../docs/networking.md#server-identities-and-mutual-tls).
  Use a nonempty hostname, trusted
  anchors and `verify: true`. Close on refusal. Pass the resulting TLS
  stream into `postgres.connect`. A bare stream carries unencrypted SQL
  and results, so reserve that mode for isolated tests.
- A nonempty password requires [SCRAM-SHA-256](https://www.postgresql.org/docs/current/sasl-authentication.html)
  and a verified server signature. Supply the password in the form stored
  by PostgreSQL, applying SASLprep beforehand if required. The driver accepts
  4,096 to 1,000,000 iterations, salts up to 128 bytes and a combined nonce
  up to 256 bytes. Omit the password for a server that requires no password.
  Cleartext and MD5 password exchanges, channel binding and GSS are unsupported.

## Session and results

- `query` sends one extended-protocol statement. Omit the last argument
  for no parameters. Each `Some(bytes)` supplies a text value, and `None`
  supplies SQL NULL. SQL, startup strings and text values must have no
  embedded NUL. The parameter limit is 65,535.
- Call `next` until `Event.Ready`. Row-producing queries emit
  `Columns(cols)`, zero or more `Row(row)` events and a `Command(tag)`
  such as `SELECT 2`. Other commands can omit column and row events.
  `column(&cols, i)` returns a name and type OID. `get(&row, i)` returns
  text, with SQL NULL distinct from empty text. Both are zero-based and
  return `Error.Index` if `i` is outside `.count`. Views borrow the buffer.
  Copy any data you need before the next read.
- The scratch buffer must fit the largest outgoing request and each
  individual incoming message body, including a complete row. A short
  buffer returns `Error.TooLarge`. An outgoing request that fails
  validation sends no bytes. After a receive error or cancelled I/O,
  close the stream and discard the client.
- SQL errors are drained through ReadyForQuery. `Error.Server(e)`
  includes a five-byte SQLSTATE in `e.code` and the first 256 bytes of
  `e.message`. If `ready(&c)` is true the stream accepts another query.
  `transaction(&c)` returns the last status byte, `I` for idle, `T` for
  a transaction and `E` for a failed transaction requiring rollback.
- Binary formats, COPY, pipelining and delivery of asynchronous
  notifications are outside this API.

## Reuse connections

Pass an array of fresh, connected streams to `postgres.pool`. The array
length fixes the capacity. The pool authenticates each stream once and
borrows the array exclusively. For example, inside an async function
with a reporting helper that accepts the client and stream:

```gyr
var pool = (await postgres.pool(&mut streams, &mut buf, "reports", "sales", password)).unwrap()
let lease = postgres.acquire(&mut pool).unwrap()
let (c, s) = postgres.session(&mut pool, lease).unwrap()
await run_report(c, s)
(await postgres.release(&mut pool, lease, &mut buf)).unwrap()
(await postgres.shutdown(&mut pool)).unwrap()
postgres.close(pool)
```

- `available(&pool)` counts idle sessions. `acquire` returns immediately
  with a lease or `Error.PoolBusy`. Multiple leases may be outstanding.
  Access them through `session` one at a time. Finish each borrow before
  accessing the pool again. Foreign, returned and stale leases are invalid.
- Drain each query before returning its lease. `release` rolls back open
  or failed transactions, executes [DISCARD ALL](https://www.postgresql.org/docs/16/sql-discard.html)
  and checks that the backend returned to idle before reusing a slot.
  An unread result, broken connection or interrupted reset retires the
  slot. Call `retire(&mut pool, lease)` to abandon a slot without I/O.
  Retired slots stay out of service until the pool is rebuilt.
- Return or retire all leases before `shutdown`, which sends Terminate
  on idle sessions. `close(pool)` ends the borrow without I/O and consumes
  the affine pool. The caller must close every stream, including retired
  streams and those from a failed pool startup. Rebuild with fresh streams.
  When using `std.tls`, account for its connection slot limit and reserve
  one additional slot if cancellation is needed.

## Cancel a running query

After sending a query and before receiving its command tag, open a fresh
connection to the same server. Apply the same TLS upgrade and certificate
verification as on the primary connection. Call
`await postgres.cancel(c, &mut control)` instead of logging in on the
control stream. Close that stream after the call. The driver sends a
[CancelRequest](https://www.postgresql.org/docs/16/protocol-flow.html#PROTOCOL-FLOW-CANCELING-REQUESTS)
using the backend key received at login, then waits for the server to
close the control connection.

Cancellation is best effort. Continue calling `next` on the original
session to receive SQLSTATE `57014` or the normal completion if the query
finished first. A server that omitted its backend key yields
`Error.NoCancelKey` before any write. If control I/O fails, retire the
session. Cancelling an in-progress Gyr read itself discards its framing
state, so issue `cancel` between calls to `next` to preserve the session.

## Test

```sh
build/gyr test lib/postgres/tests
PG_BINDIR="$(pg_config --bindir)" sh test/postgres/run.sh build/gyr .
```

The unit suite uses in-memory streams. The integration harness compiles
the example and starts an isolated PostgreSQL cluster on loopback when
server tools are available to an unprivileged user. It cancels a running
statement, streams 50,000 rows through 256 bytes of scratch space, and
checks 12 rounds of rollback and session reset. Set
`GYR_POSTGRES_REUSE=1000` for a longer reuse test. When PostgreSQL has
OpenSSL support and the OpenSSL command is available, the harness runs
the checks again over verified TLS.
