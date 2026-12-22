# QUIC streams for synchronization

Use one authenticated QUIC v1 connection for independent, ordered byte
streams. For example, send a snapshot on one stream and live edits on
another. A receiver can process an edit while the snapshot is still
arriving. The application defines record framing, update order across
streams, authorization and conflict handling.

## Requirements

QUIC packet protection, the TLS 1.3 handshake, loss recovery and streams
are implemented in Gyr. The executable uses the host's UDP, random and
trust-store APIs on Linux, macOS and Windows. There is no third-party
runtime to install. Add these entries to the host project's `gyr.toml`.

```toml
[deps]
quic = { lib = "quic" }

[std]
features = { net = ["tls"] }
```

## Authentication

`listen(addr, chain, key, client_ca, alpn)` loads a PEM certificate chain
(leaf first) and matching unencrypted PKCS#8 or SEC 1 key. Supplying
a nonempty PEM `client_ca` path requires a client certificate on every
connection. Omitting it enables server-only authentication. Use port
zero for an ephemeral port and read it with `local_addr(&listener)`.

`connect(addr, name, ca_file, chain, key, alpn)` verifies the server
against the PEM CA file or, if omitted, the system roots. A DNS name
is sent as SNI and checked against DNS subject alternative names. An
IP literal is checked against IP subject alternative names without SNI.
Supply both `chain` and `key` to present an identity when requested.
Both peers default to ALPN `gyr-sync/1`. File paths are limited to
4,095 bytes and names to 253 bytes. File reads are synchronous.

A peer can use the same certificate in both roles.
It must allow both server and client authentication. Use a private CA
and the cluster protocol on every dial and listener.

```gyr
use quic
use os.socket

fn listen_cluster(addr: socket.SocketAddr) -> Result<quic.Listener, quic.Error> {
    quic.listen(addr, "peer.pem", "peer-key.pem", "ca.pem", "counter/1")
}

fn dial_cluster(addr: socket.SocketAddr, name: &[u8]) -> Result<quic.Connection, quic.Error> {
    quic.connect(addr, name, "ca.pem", "peer.pem", "peer-key.pem", "counter/1")
}

fn binding(c: &quic.Connection) -> Result<[u8; 32], quic.Error> {
    var out: [u8; 32] = [0; 32]
    quic.export_keying_material(c, "counter/1 binding", "", &mut out)?
    Ok(out)
}
```

The binding is available after `poll` returns true. Derive a fresh one
after every reconnect. For a reconnecting client, call
`client_keying_material(&client, generation, label, context, out)` in
`Resync` or `Online`. The exporter uses the TLS 1.3 exporter master
secret, the supplied label and the hash of the context.

## Peer links

Import `quic.peers` for mutually authenticated control and bulk connections.
The application chooses a protocol identifier (ALPN), its message codes and
the metadata it advertises. See the [echo service](peer_tests/src/main.gyr)
and [replicated counter](cluster_tests/src/main.gyr) for two applications.

```gyr
use quic.peers

const ALPN: [u8] = "counter/1"
const UPDATE: peers.Kind = peers.Kind { code: 12, class: peers.Class.Control }
const SNAPSHOT: peers.Kind = peers.Kind { code: 24, class: peers.Class.Bulk }
```

Use the same ALPN in `peers.listen`, `peers.connect`, `peers.route` and
`Identity.alpn`. Choose 1–56 bytes with no NUL. The peer protocol uses
the ALPN followed by ` binding` as its TLS exporter label and prefixes
the role and secret proofs with the ALPN. Registering a connection checks
the route’s protocol, remote name, class and channel binding.

1. Supply the certificate chain, private key and CA paths in
   `peers.Credentials`. Call `peers.listen(addr, &keys, &ALPN)` and
   `await quic.incoming(&mut listener)`, or dial a `host:port` address
   with `peers.connect(address, &keys, &ALPN)`. Use `quic.check_identity`
   to check the local files and key match before opening a socket.
2. Run `await peers.welcome(&c, &id)` on the accepting side and
   `await peers.introduce(&c, &id, class)` on the dialing side before
   opening other streams. Close failed connections. Use `welcome_if` with
   an `Admission` policy to inspect the peer before sending a welcome.
3. Keep a `peers.route(name, class, &ALPN)` per remote peer and traffic
   class. `register` takes ownership of the verified connection. The
   smaller peer name wins competing dials. Continue servicing `retiring`
   during the configured grace period. `tick` polls both connections and
   closes expired ones. Call `await peers.maintain` regularly to dial,
   reauthenticate, ping control links and reconnect with backoff. Pass the
   original generation to `lost` when reporting asynchronous failure.
   Call `peers.close` to release both slots.
4. Send a request with `await peers.call(&mut route, UPDATE, body, &mut out, 5.s())`.
   The kind’s class must match the route. On a raw connection,
   `peers.request` and `peers.send` take a u8 code and the caller chooses
   the connection. Codes 240 and 241 are reserved for hello and ping.
   For incoming streams, call `await quic.next`, then `await peers.read`
   in a handler. A ping is handled automatically. Otherwise dispatch
   `out[2..message.end]` by `message.kind`, use `peers.respond` for a
   reply and release the stream. Successful replies include a status
   byte at offset zero, with the payload in `out[1..n]`.

### Identity and application metadata

Peer names are 1–64 ASCII letters, digits, dots, hyphens or underscores.
Supply a token of at least 16 bytes. Both endpoints must prove possession
of the token and the same set of named secrets. Use an empty secret
slice at both ends if the token is sufficient. Metadata cannot disable
verification. The example below takes `token` from the application.

```gyr
let secrets: [peers.Secret; 0] = []
let id = peers.Identity {
    alpn: &ALPN, name: "worker-1", token: token, secrets: &secrets,
    metadata: "{\"zone\":\"east\",\"rank\":3}",
}
```

Set `Identity.metadata` to an empty slice or a JSON object. The encoder
merges its fields into the top-level hello. The receiver exposes them as a
JSON object in `Peer.metadata`, or `{}` when none were sent. Duplicate
top-level keys and attempts to override `protocol`, `name`, `class`, `proof`
or `secrets` are rejected, including escaped spellings. The hello fits in
64 KiB and a 2,048-node JSON parser. The metadata object can occupy up to
12 KiB, with up to 256 bytes per top-level key.

Applications migrating from fixed hello fields should put addresses,
versions, capabilities and other application fields in metadata. Validate
membership and configuration in an `Admission` implementation with
`fn admit(&self, peer: &peers.Peer) -> bool`. Pass it as the last argument
to `welcome_if` before answering an incoming hello, `introduce_if` for a
direct dial or `maintain_if` for every new outbound connection on a route.
These checks run after proof verification. A rejected peer returns
`Error.Refused` and never becomes active on the route.

### Route settings

Start with `peers.DEFAULT_ROUTE` and pass the result to `peers.route`.

```gyr
var settings = peers.DEFAULT_ROUTE
settings.ping_interval = 2.s()
settings.ping_timeout = 4.s()
settings.initial_retry = 250.ms()
settings.max_retry = 8.s()
settings.duplicate_grace = 1.s()
settings.transport.max_message = 1024 * 1024
var route = peers.route("worker-2", peers.Class.Control, &ALPN, settings).unwrap()
```

By default control links ping every second with a 3 s timeout. A zero
interval disables pings. Retries start at 100 ms and double up to 5 s.
The initial delay must be at least one microsecond and no greater than
the maximum. Duplicate links retire after 5 s by default. A zero grace
period retires them on the next tick.

The transport settings apply to each outbound dial. Supply a
`quic.Options` value as the final argument to `peers.listen` for accepted
connections or `peers.connect` for direct dials. `handshake_ms` also
sets the timeout for individual peer hello operations. To make clients
prove their address first, set `retry` in the listener's options as shown
under [address validation](#address-validation). `peers.connect` and
routes answer a Retry packet without any setting.

## Async transport

`ready`, `incoming`, `exchange`, `next`, `read_message`, `reply` and
`closed` drive the socket while waiting. Each message ends at FIN. A
single deadline on `exchange` covers opening a stream, sending and waiting
for the optional reply. Supply a destination slice as the reply limit.
Oversized messages or replies return `Error.TooLarge`. Each endpoint's
`Options.max_message` limits sends and receives, including frame headers
and peer hellos. It must be positive and defaults to 64 MiB. Raw stream
reads and writes are independent of this limit. Use `remote` for the peer
address.
`shutdown` drains queued frames before sending a close reason.
`disconnect` sends the close immediately. Both leave the handle for
`close`. `stop` consumes a listener and closes its inbound connections,
while `close_listener` lets accepted connections continue.

## Address validation

A listener can answer the first packet of a new client with a
[Retry packet](https://www.rfc-editor.org/rfc/rfc9000#section-8.1.2). It
allocates a connection only when the client returns the token, so packets
from forged addresses cannot fill the backlog. The check costs one round
trip per connection.

```gyr
fn listen_public(addr: socket.SocketAddr) -> Result<quic.Listener, quic.Error> {
    var options = quic.CLUSTER_OPTIONS
    options.retry = quic.Retry.Above(32)
    quic.listen(addr, "peer.pem", "peer-key.pem", "ca.pem", "counter/1", options)
}
```

| `Options.retry` | Listener behavior |
| --- | --- |
| `Retry.Never` | Accept every first packet, up to `backlog`. The default. |
| `Retry.Always` | Validate every client. |
| `Retry.Above(n)` | Validate new clients while `n` or more handshakes are unfinished, including those already returned by `accept`. |

Tokens are authenticated with a random key per listener and bound to the
client's address and port and the connection IDs of the attempt. They
expire after the listener's `handshake_ms`. A forged, expired or relocated
token gets an `INVALID_TOKEN` close, which the client reports as
`Error.Closed`. A `client` then redials. The listener does not remember
used tokens, so someone who can observe a client's packets can repeat them
from the same address until they expire. Tokens the listener did not
issue, such as those from another server's `NEW_TOKEN` frame, count as
absent.

Clients need no setting. They follow at most one Retry per attempt, before
any other packet, and check the connection IDs against the server's
transport parameters. `quic.retried(&connection)` tells either side whether
it happened. Tokens over 1,000 bytes are ignored. `NEW_TOKEN` frames are
accepted and dropped. If the server's version negotiation packet does not
list version 1, the attempt fails with `Error.Protocol`. The listener
ignores packets of other versions.

## Scope and limits

This is a bounded QUIC v1 implementation for a single event loop.
It uses X25519, ChaCha20-Poly1305 with SHA-256, AES-128-GCM for Initial
packets, and P-256 or Ed25519 signing keys. The local DER chain limit is
4 KiB, the root bundle buffer is 256 KiB and each incoming handshake
flight is limited to 16 KiB. See [TLS](../../docs/networking.md#verifying-a-tls-server) for the
certificate verification profile.

Sockets, sessions and stream buffers use anonymous mappings allocated
on demand and released with their owners. Each stream has a 16 KiB
sliding receive window. The optional final `Options` argument to
`listen`, `connect` and `client` controls bidirectional stream credit,
the pending handshake backlog, address validation, handshake timeout, idle
timeout and keepalive interval. Defaults are 1,024 streams per connection, 128 pending
handshakes per listener and a 10 s handshake timeout. The default local
idle and keepalive timers are disabled. `peers.listen` and `peers.connect`
default to `CLUSTER_OPTIONS` with a 10 s idle timeout and 2 s keepalive.

The sender uses a bounded packet window and RTT-based
retransmission with backoff. It responds to peer key updates. There is
no migration, 0-RTT, resumption, HTTP/3 or datagram extension.
Use application deadlines. This implementation has not undergone an
independent security audit.

## Event loop

Call `accept(&mut listener)` regularly to receive incoming connections.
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
  identifies a certificate or handshake verification failure. Its
  numeric detail is a TLS alert or QUIC crypto error. `Error.Crypto`
  indicates a local cryptographic failure.
- Release each affine handle once. Call `finish` to send FIN and keep
  polling for the peer's reply or application acknowledgment. Then
  `close_stream(stream)`, `close(connection)` and
  `close_listener(listener)`, in that order. Closing an unfinished
  stream queues a FIN. Closing the connection requests rapid shutdown
  and does not guarantee delivery of queued updates.

## Reconnection and checkpoints

For automatic recovery, replace `connect` with
`client(addr, name, ca_file, policy)`, call `drive(&mut client)` on each
event-loop turn, then release the owner with `close_client(client)`.
The optional `policy` defaults to `DEFAULT_RETRY`. Setup errors such as
an unreadable CA file are returned immediately. For mutual TLS, pass
`chain`, `key` and `alpn`
after `policy`. The client copies the endpoint, name, paths and ALPN.
Every redial reopens the files and runs a fresh authenticated handshake.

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

Run `./test/run.sh quic` or `lib/quic/tests/run.sh build/gyr`. The runner
uses ephemeral loopback ports and [test-only PEM files](tests/fixtures).
Never use these public test keys for a deployment. The [tests](tests/quic.gyr)
cover mutual TLS, exporter agreement, missing and untrusted
identities, key usage, name and ALPN rejection, shared listeners, stream
credit, malformed datagrams, idle partitions, canceled transfers,
shutdown and a 1 MiB transfer through a relay that drops the
first Initial and 12 encrypted data packets. The [Retry tests](tests/retry.gyr)
lose, damage, delay, forge and replay the first packets of an attempt and
check the integrity tag against RFC 9001. The recovery test reuses
one listener and client for 16 connections. It checks a checkpoint round trip after every reconnect
and rejects stale acknowledgments. For a longer run in one process, set
`QUIC_GENERATIONS` to a positive integer up to 1,000,000. The soak test
has a 600 s limit. The peer executable also tests concurrent connections,
proofs, admission in both directions, duplicate links, redial, different
frame limits at each endpoint and an exact 64 MiB snapshot.
It can run against a reference peer from the fixture directory. Set
`QUIC_TEST_DIAL` to the address of a peer named `remote` with control and bulk
echo handlers, or set `QUIC_TEST_SERVE=1` to print the bound address and
answer one incoming request. Use the test identity and secrets in
[the example](peer_tests/src/main.gyr).

```sh
QUIC_GENERATIONS=1000 lib/quic/tests/run.sh build/gyr
```

### Local three-node test

Run `lib/quic/cluster_tests/run.sh build/gyr` for the
[replicated counter test](cluster_tests/src/main.gyr). It builds one Gyr
binary and runs three processes on ephemeral IPv4 loopback ports. Alpha
updates Bravo over a control link. Bravo sends its counter to Charlie
over a bulk link. Alpha reads Charlie independently and verifies 7.
After Charlie exits cleanly, Bravo advances to 12. A new Charlie starts
at zero, and Bravo reconnects and sends the current value. The test
checks both the new connection generation and the final readback.

The processes use distinct peer names and share the bundled test
certificate. The counter is in memory. This exercises peer transport
and application-driven catch-up across a restart.
