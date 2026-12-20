# QUIC streams for synchronization

Use one authenticated QUIC v1 connection for independent, ordered byte
streams. For example, send a snapshot on one stream and live edits on
another. A receiver can process an edit while the snapshot is still
arriving. The application defines record framing, update order across
streams, authorization and conflict handling.

## Requirements

Add `quic = { lib = "quic" }` under `[deps]` in a native host project.
The package links directly to the [OpenSSL QUIC client](https://docs.openssl.org/3.5/man7/ossl-guide-quic-client-block/)
and [server](https://docs.openssl.org/3.5/man7/ossl-guide-quic-server-block/)
APIs. Use OpenSSL 3.5 or later built with QUIC enabled.

- On Linux, install the development package providing `libssl.so` and
  `libcrypto.so` in the dynamic loader's search path.
- On Apple Silicon macOS, the package uses Homebrew's
  `/opt/homebrew/opt/openssl/lib`. The system LibreSSL lacks these APIs.
- On Windows x86-64, make the OpenSSL DLLs `libssl-3-x64.dll` and
  `libcrypto-3-x64.dll` available to the loader, for example beside the
  executable. Cross-compiling the image does not require the DLLs.

Both peers negotiate the ALPN identifier `gyr-sync/1`. The client checks
the server's certificate chain and DNS name. The server does not request
a client certificate. Authenticate clients in the application before
allowing them to read or change private data. This transport provides
bidirectional streams. It does not implement HTTP/3, QUIC datagrams,
session resumption or 0-RTT.

## Event loop

`listen(addr, chain, key)` takes a socket address and paths to a PEM
certificate chain and matching unencrypted private key. Use port zero
for an ephemeral port and read it with `local_addr(&listener)`. Call
`accept(&mut listener)` regularly to drive incoming handshakes.

`connect(addr, name, ca_file)` takes an IPv4 or IPv6 destination and
a DNS name for SNI and verification. Omitting the PEM CA file uses
OpenSSL's default trust store. The DNS name can contain up to 253 bytes,
file paths up to 4,095 bytes. Embedded NULs are rejected. Reading keys
and certificates is synchronous.

Both `connect` and `accept` return a connection that may still need a
handshake. From one event loop, call `poll(&mut connection)` frequently
on each connection, including while idle. It returns `Ok(false)` during
the handshake and `Ok(true)` once streams can be used. This also handles
acknowledgments and retransmissions. There is no background worker.
Set application deadlines for handshakes and transfers. Close a connection
if polling returns an error.

After the handshake, either peer may call `open_stream(&mut connection)`.
Write data or call `finish` to make the stream visible to the peer's
`accept_stream(&mut connection)`. The stream identifier from `id(&stream)`
is shared by both ends of that stream.

```gyr
use quic

// Call once per event-loop turn with the same update and offset.
// Stop calling when it returns true. The peer can still reply.
fn send_update(s: &mut quic.Stream, data: &[u8], offset: &mut usize) -> Result<bool, quic.Error> {
    if offset < data.len() {
        match quic.write(s, &data[offset..data.len()]) {
            Ok(n) => { offset += n }
            Err(quic.Error.Again) => return Ok(false),
            Err(e) => return Err(e),
        }
        if offset < data.len() { return Ok(false) }
    }
    quic.finish(s)?
    Ok(true)
}
```

- `Error.Again` means retry later after polling. A blocked write must
  be retried with identical bytes. A successful write can be partial.
- `read(&mut stream, &mut buffer)` returns a count. With a nonempty
  buffer, zero means the peer finished sending. Each call may return a
  fraction of a record or several records.
- `Error.NotReady` means the handshake is incomplete. `Error.Verify`
  carries the certificate verification result. `Error.Crypto` carries
  the first OpenSSL error code, or zero when no code was available.
- Release each affine handle once. Call `finish` to send FIN and keep
  polling for the peer's reply or application acknowledgment. Then
  `close_stream(stream)`, `close(connection)` and
  `close_listener(listener)`, in that order. Closing an unfinished
  stream can reset it. Closing the connection requests rapid shutdown
  and does not guarantee delivery of queued updates.

## Reconnection and checkpoints

For automatic recovery, replace `connect` with
`client(addr, name, ca_file, policy)`, call `drive(&mut client)` on each
event-loop turn, then release the owner with `close_client(client)`.
The optional `policy` defaults to `DEFAULT_RETRY`. Setup errors such as
an unreadable CA file are returned immediately. The client stores a copy
of the endpoint, DNS name and CA path. Every redial reopens the CA file
and runs a fresh authenticated handshake.

| Result from `drive` | Action |
| --- | --- |
| `Ok(State.Connecting)` | Keep driving the handshake. |
| `Ok(State.Backoff)` | Close old streams and discard partial receive buffers. Wait for `retry_after(&client)` before driving again. |
| `Ok(State.Resync(g))` | Open a fresh `resync_stream(&mut client, g)` once. Exchange an application checkpoint and call `synced(&mut client, g)` only after confirming the peer's reply. |
| `Ok(State.Online(g))` | Use `open_update(&mut client)` and `accept_update(&mut client)` for normal streams. Keep driving the connection. |
| `Err(e)` | Recovery has stopped. Close the streams and client. |

The initial connection also enters `Resync`. A generation starts at one,
is local to a single client and increments on every successful handshake.
Match delayed acknowledgments to their original generation. A stale call
to `synced` returns `Error.NotReady`, as does opening an update stream
before the current generation has synchronized.

QUIC stream IDs can repeat after reconnect. Keep a durable application
cursor, such as the sequence number of the last committed edit, separate
from transport IDs and write offsets. On each new connection, authenticate
the client and send its cursor over the resync stream. The peer can
return missing edits or request a snapshot. Deduplicate by application
sequence number if an acknowledgment was lost. The transport never
replays pending writes or promises exactly-once delivery.

The default policy allows five retries with a 100 ms delay that doubles
up to a 3 s ceiling. Each handshake has 10 s and each checkpoint exchange
has 30 s. The retry budget resets only after `synced`. A timeout, peer
closure or network failure triggers recovery. Certificate verification
errors and ALPN mismatches reported as `Error.Protocol` are terminal.

A peer can disappear without delivering a close packet. When waiting for
a reply in `Online(g)`, call `watch_peer(&mut client, g, 5.s())` to start
a five-second response deadline. Refresh it only when the application
receives meaningful progress. Pass `0.ns()` once no response is pending.
Keep calling `drive` throughout. Expiry triggers recovery even if transport
acknowledgments are still arriving. A late refresh returns `Error.Timeout`.
Each synchronized connection starts with this deadline disabled, so an
idle connection can remain open when no exchange is pending.

Call `reconnect(&mut client)` to request recovery explicitly. This uses the
same retry budget. Repeated calls during backoff leave the timer unchanged.

## Tests

Run `./test/run.sh quic` or `lib/quic/tests/run.sh build/gyr`. With
`pkg-config` and the OpenSSL command-line tools installed, the runner
generates a temporary certificate and uses loopback UDP on ephemeral
ports. The [tests](tests/quic.gyr) cover a split binary reply, hostname
rejection without retries, handshake and resync timeouts, a silent peer,
and a 1 MiB transfer through a UDP relay that drops 12 encrypted
datagrams. The recovery test reuses one listener and client for 16
connections. It checks a checkpoint round trip after every reconnect
and rejects stale acknowledgments. For a longer run in one process, set
`QUIC_GENERATIONS` to a positive integer up to 1,000,000. The soak test
has a 600 s limit.

```sh
QUIC_GENERATIONS=1000 lib/quic/tests/run.sh build/gyr
```
