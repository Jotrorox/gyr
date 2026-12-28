# Networking and HTTPS

The [HTTPS client](../examples/https_client/src/main.gyr) takes a DNS name, verifies the server with the system roots, requests `/` and prints the HTTP status and body size. Run it from the repository root with a built compiler.

```sh
build/gyr build examples/https_client -o /tmp/https_client
/tmp/https_client example.com
```

The example keeps an 8 KiB work buffer and reserves 512 KiB for roots. Download size is independent of both. It makes one request and leaves redirects to the caller.

## Addresses and DNS

`net` and `os.socket` share `IpAddr` and `SocketAddr`. Wrap old four-byte `ip` fields in `IpAddr.V4`. Both variants take bytes in network order. IPv6 scope IDs are unsupported.

```gyr
let local = net.SocketAddr { ip: net.IpAddr.V4([127, 0, 0, 1]), port: 8080 }
let conn = (await net.connect_addr(local))?
```

Use `net.listen_addr`, `net.udp_addr`, `net.send_addr` and `net.try_send_addr` for explicit endpoints. Reply to a datagram using its `peer` field. The older IPv4 word APIs still work, and the legacy datagram field `addr` is zero for IPv6.

- **Tier 3** — `socket.localhost6(port)` and `socket.any6(port)` construct IPv6 endpoints. `socket.resolve(name, &mut ips)` copies addresses into a caller-owned array and returns the count. Pass `socket.Family.V4` or `socket.Family.V6` as a third argument to filter. Both `await net.connect_host(name, port)` and `await tcp.connect_host(name, port)` from `os.socket.tcp` try up to 16 addresses sequentially in OS order. The underlying `getaddrinfo` lookup blocks the calling thread, including when called from an async task.
- **Tier 2** — Start the network task and obtain DNS through DHCP or call `net.set_dns(server_ipv4)`. Seed the stack with `net.seed`. The resolver sends one UDP query with a five-second timeout and accepts replies up to 512 bytes, including ordered CNAME answers. There is no TCP retry for truncated replies. The device stack transports IPv4 only. It can return AAAA records over IPv4, but connecting or binding to an IPv6 endpoint returns `NoRoute`.

On both tiers, `await net.lookup(name, false, &mut ips)` asks for A records and `true` asks for AAAA. The default `await net.resolve(name, &mut ips)` uses both families on hosts and A on devices.

## Keeping device images small

The device stack selects features from the functions the program reaches.
There are no feature switches to keep in sync with your imports. For
example, after starting the device, a static IPv4 server can use

```gyr
net.init(mac)
net.set_addr(net.ip(10, 0, 0, 2), net.ip(255, 255, 255, 0), 0)
let _ = spawn net.run(dev)
var listener = net.listen(80, 1).unwrap()
```

A gateway of zero restricts this example to the local network. For DHCP
use `net.dhcp()` in place of `set_addr` and wait for `net.up()`. If both
modes are reachable, the image supports both. Setting a fixed address
cancels any queued DHCP transmission. Calling `net.dhcp()` can start it again.

| Application use | Device storage and code |
|---|---|
| `listen` or `try_connect` (including async wrappers) | TCP connection table, timers and the relevant passive or active open path. Only listeners need a listener table. |
| TCP reads and writes | Separate rings per enabled direction. Without a reader TCP still tracks occupied window space and unread data on close. |
| DHCP | Lease state, retries, renewal, rebinding and UDP framing on port 68. No general UDP socket or datagram queue is needed. |
| UDP receive or send | One receive queue per configured socket for reads, one shared packet and a deadline for sends. A stats reader can observe queue overflow even without reads. |
| `resolve`, `lookup` or `connect_host` | DNS packet parsing and UDP sockets. A-only queries can drop AAAA decoding. Reading `dns()` alone keeps the server address without a resolver. |
| `stats()` | Counters and the validation paths needed to distinguish malformed frames, bad checksums, closed ports and drops. |

ARP replies and ICMP echo use the incoming station address. A receive-only
UDP application can answer them without keeping a neighbour cache.
It waits directly for frames unless the application reads `net.now()`,
which keeps the periodic clock update. TCP,
UDP sends and unicast DHCP renewal require the cache. An image without TCP
or statistics ignores TCP traffic. A TCP endpoint still handles closed
ports, retransmissions and resets. Hosts continue to use OS sockets.

Size the enabled tables in `gyr.toml`. For one full-duplex TCP connection
and one UDP socket capable of queuing a 512-byte DNS answer, use

```toml
[memory]
net = { connections = 1, rx = "536 B", tx = "536 B", sockets = 1, udp = "520 B" }
```

The receive queue uses eight bytes of metadata per datagram. The default
512-byte queue fits a single 504-byte payload. It is a byte ring. Reading
a short prefix discards the rest of that datagram without shifting later
packets. Headers can wrap, so no padding reduces capacity. Concurrent lookups need
separate sockets while outstanding. A listener's backlog limit does not
resize the global table. Count connections in closing states too. On RV32,
each TCP slot costs 84 bytes plus its retained rings. A full-size frame
pair costs 3,032 bytes independently of socket counts. Keep synchronous
formatting scratch out of async handlers and size a dynamic pool from
`gyr size --tasks`, including alignment and every simultaneous handler.

The C3 example uses a 32-byte text buffer for the longest possible JSON
reading, including the sign and three fractional digits. If you expand
the schema, check the longest encoded value and increase the buffer as
needed. The request buffer is separate. Keep it across calls so the
reader can parse a complete pipelined request in place. A partial
request moves to the front before the next read. Views into the buffer
are valid only until it is reused.

Use `gyr size -v` for the final statics and source costs. The `net` RAM
line excludes the separately listed driver task. Check `gyr ir --after
mconst` for handler names before inlining. The [size matrix](../bench/net.sh)
checks both views. The [C3 report](../bench/esp32c3.md) includes measured
costs for each example.

## Verifying a TLS server

Enable TLS in the project's `gyr.toml`.

```toml
[std]
features = { net = ["tls"] }
```

Pass a nonempty DNS name as `ClientConfig.host` for SNI and DNS subject alternative name matching. An empty name skips both. Set `verify: true` and pass concatenated DER certificates as `anchors`. Both fields borrow runtime slices through the handshake. Host programs can fill a buffer with `tls.system_roots(&mut buf)` or `tls.load_pem(path, &mut buf)`. Use only the returned byte count. On error, discard the buffer contents.

The host loader reads standard Linux PEM paths, macOS Security framework anchors or the Windows ROOT store. On [iOS](ios.md) and WASI, `tls.system_roots` reads the PEM file named by `SSL_CERT_FILE`. An iOS app can also bundle a PEM file under `assets/` and pass its path to `tls.load_pem`. Gyr verifies the supplied chain itself. It checks signatures, validity dates, CA constraints, path lengths and key usage. It rejects unsupported critical extensions. It does not evaluate revocation or reproduce the platform's trust policies.

`tls.connect` reads the host wall clock. On devices, use `tls.connect_at(stream, &cfg, unix_seconds, "http/1.1")` with trusted UTC time. Verification fails without a clock. Supply secure entropy for the device's random generator.

The optional `alpn` argument to `connect`, `connect_at`, `connect_p256` and `accept` specifies one protocol. Check `tls.negotiated(&conn)` before using a protocol that requires explicit negotiation. The peer may omit ALPN.

`tls.connect` and `tls.connect_at` offer X25519 for key exchange. For a server requiring secp256r1, such as a [PostgreSQL](../lib/postgres/README.md) server configured with `ssl_ecdh_curve = 'prime256v1'`, use `tls.connect_p256(stream, &cfg)`. It offers P-256 and applies the same certificate checks.

The default is [TLS 1.3](https://www.rfc-editor.org/rfc/rfc8446) with SHA-256 and either ChaCha20-Poly1305 or AES-128-GCM. Both ends can sign with Ed25519, P-256 or RSA-PSS/SHA-256. Verification also supports P-384/SHA-384 and RSA PKCS#1 v1.5 certificate signatures with SHA-256, SHA-384 or SHA-512. RSA verification supports exponent 65537 and full-width 2048–4096-bit moduli in 32-bit increments.

### Connecting to a TLS 1.2 database

Set the final `allow12` argument to `true` for a peer that may require [TLS 1.2](https://www.rfc-editor.org/rfc/rfc5246). For example, after a successful database protocol upgrade request, call `tls.connect(tcp, &cfg, "", None, true)`. The client offers both versions in one handshake. Use `tls.is_tls12(&conn)` to check the selected version. Servers can opt in with `tls.accept(tcp, &cred, "", None, true)`.

TLS 1.2 requires ECDHE (X25519 or P-256), ECDSA or RSA authentication, AES-128-GCM, SHA-256, [extended master secret](https://www.rfc-editor.org/rfc/rfc7627) and secure renegotiation signaling. Gyr signs with P-256 or RSA-PSS in this mode. There is no renegotiation or session resumption. Reconnect before either direction reaches 2²⁴ records.

The software AES implementation uses key-dependent table lookups and is vulnerable to timing side channels. This implementation has not received an independent security audit.

### Server identities and mutual TLS

`tls.identity_from_der(key_der, chain)` accepts concatenated DER certificates, leaf first, and checks that the public key matches the leaf. The private key can be unencrypted PKCS#8, SEC 1 for P-256, or PKCS#1 for RSA. RSA signing supports two-prime 2048, 3072 and 4096-bit keys with equal-width factors and exponent 65537. For a PEM key, read the file into a mutable buffer, call `tls.decode_key_pem(&mut buf[0..len])` and pass the returned DER prefix. Keep both inputs alive through the handshake. Existing P-256 and Ed25519 credential files still work with `tls.accept` and `tls.as_identity(&cred)`.

On the server, supply a `ClientAuth` policy to require a certificate. This example restricts clients to a specific DNS name and trust bundle. An empty `name` admits any valid client under the supplied anchors. Use a dedicated client CA for that case. The server verifies the client purpose, time, trust chain and handshake signature before returning the connection.

```gyr
let id = tls.identity_from_der(key_der, chain)?
let policy = tls.ClientAuth { anchors: client_roots, name: "worker.local", now: unix_seconds }
var conn = (await tls.accept_identity(tcp, id, "http/1.1", Some(&policy)))?
```

On the client, pass `Some(id)` as the argument after ALPN, for example `tls.connect(tcp, &cfg, "http/1.1", Some(id))`. The client presents the identity only when requested. An omitted identity produces an empty certificate list on request. With TLS 1.3, a rejection by the server can arrive on the first application read.

### Issuing development and cluster certificates

`tls.generate_p256()` generates a private key. `tls.issue_p256` takes the subject's uncompressed public point, the signing key, an optional issuer certificate and a caller-owned output buffer. It writes one DER certificate and returns the byte count. Use trusted Unix seconds for validity. The common name takes 1–64 printable ASCII bytes. DNS names are ASCII hostnames and IP addresses are 4 or 16 bytes in network order. A server certificate needs at least one DNS or IP name.

```gyr
let key = (await tls.generate_p256())?
let names: [&[u8]; 1] = ["localhost"]
let ip: [u8; 4] = [127, 0, 0, 1]
let ips: [&[u8]; 1] = [&ip]
let params = tls.CertificateParams {
    common_name: "localhost", dns: &names, ips: &ips,
    not_before: now - 60, not_after: now + 86400,
    ca: false, server: true, client: false,
}
var der: [u8; 1024] = [0; 1024]
var pkcs8: [u8; 150] = [0; 150]
let n = (await tls.issue_p256(&params, &key.public, &key, None, &mut der))?
let k = tls.p256_pkcs8(&key, &mut pkcs8)?
let id = tls.identity_from_der(&pkcs8[0..k], &der[0..n])?
```

For a private root, set `ca: true`, clear both leaf purposes and self-sign with `None`. Parse its exact DER slice with `tls.x509_parse`. Generate a separate key for each node and pass its public point, the root signing key and `Some(&root_cert)` to issue the leaf. Choose `client`, `server` or both. The root can issue leaves only, and the leaf validity interval must fit inside the root's. See the [complete cluster example](../test/tls/mutual/mutual.gyr).

Use `tls.certificate_pem(der, out)` and `tls.pkcs8_pem(pkcs8, out)` for PEM output. Both take the exact DER slice and return the number of bytes written. Private keys are unencrypted. Protect their buffers and files.

## Streaming HTTP/1.1

Keep one `http.reader()` per connection. It preserves up to 512 bytes of read-ahead across messages. Call `read_request_head` or `read_response_head` with a separate buffer large enough for the start line and headers. The returned views borrow that buffer. For a response to HEAD, pass `true` as the fourth argument.

```gyr
var r = http.reader()
var head: [u8; 4096] = [0; 4096]
var buf: [u8; 1024] = [0; 1024]
let response = (await http.read_response_head(&mut conn, &mut r, &mut head))?
loop {
    let n = (await http.read_body(&mut conn, &mut r, &mut buf))?
    if n == 0 { break }
    // Consume buf[0..n] here.
}
```

Drain the body before reading the next head. The reader handles content lengths, chunked coding with trailers, and responses delimited by close. Each chunk size or trailer line is limited to 512 bytes. For a bounded collection on Tier 1+, `collect_body(&mut conn, &mut r, &mut data, limit)` appends to a `[u8; >..]` data stack. After a 101 upgrade use `read_raw` with the same reader to recover bytes already received. For a WebSocket upgrade, pass the reader to `ws.upgrade` and let the session handle framing. Applications handle SSE events.

The buffered `read_request` and `read_response` APIs still take a `[u8; ..N]`. Allow `http.trailer(N)` bytes for bookkeeping, four bytes up to 65,535 and eight above.

For custom headers, pass complete CRLF-terminated lines as the final argument to `request`, `respond` or `begin_chunked`. The compact response writers take trusted header bytes and fit the complete head into 128 bytes. Use `request_head` or `response_head` to validate custom lines, report errors and stream larger header sets. The writer owns Host and message framing. Keep untrusted control characters out of the host, path and content type.

```gyr
(await http.response_head(&mut conn, 200, "text/event-stream", "Cache-Control: no-cache\r\n", None))?
await http.chunk(&mut conn, "data: ready\n\n")
await http.end_chunked(&mut conn)
```

With `None`, send one or more chunks and finish with `end_chunked`. With `Some(n)`, write exactly `n` bytes directly to the stream. The same choice applies to uploads through `request_head`.

## WebSockets

`use std.ws` brings in a [WebSocket version 13](https://www.rfc-editor.org/rfc/rfc6455) client and server. Both use the same async `Stream` as HTTP. A project can use them directly without a package or a feature flag. For `wss://`, establish TLS first with HTTP/1.1 as the application protocol. See [verifying a TLS server](#verifying-a-tls-server) and the [TLS round trip](../test/ws/wss/secure.gyr).

### Try a local echo

Build the [example](../examples/ws_echo/src/main.gyr) and start the server.

```sh
build/gyr build examples/ws_echo -o /tmp/ws_echo
/tmp/ws_echo server 8080
```

In another terminal run `/tmp/ws_echo client 8080 "hello"`. The server binds to loopback, echoes text and binary messages up to 4096 bytes and exits after one connection. Restart it to try a browser client from a page that permits local WebSocket connections.

```js
const socket = new WebSocket("ws://127.0.0.1:8080/")
socket.onopen = () => socket.send("hello from the browser")
socket.onmessage = event => {
  console.log(event.data)
  socket.close(1000, "done")
}
```

For a physical device, see the [ESP32-C3 SuperMini browser test](../examples/ws_supermini/README.md). A loopback relay forwards the browser's bytes to the board over USB. The board performs the upgrade, echoes messages and handles Close. The [Autobahn runner](../test/ws/autobahn/README.md) checks host clients and servers against the protocol suite.

### Open a session

Supply a connected stream and enough space for the HTTP head. The session retains the HTTP reader, including up to 512 bytes read ahead. Reuse the head buffer for messages as soon as the handshake returns.

```gyr
var buf: [u8; 4096] = [0; 4096]
var s = (await ws.connect(&mut conn, &mut buf, "device.local:8080", "/readings"))?
(await ws.send_text(&mut conn, &mut s, "subscribe"))?
loop {
    let msg = (await ws.receive(&mut conn, &mut s, &mut buf))?
    match msg.kind {
        ws.Kind.Text => fmt.println("{}", &buf[0..msg.len]),
        ws.Kind.Binary => fmt.println("{} bytes", msg.len),
        ws.Kind.Pong => {}
        ws.Kind.Close => break,
    }
}
```

- **Client** — Pass a Host value, including any non-default port, and a path beginning with `/`, including any query. Optional arguments after the path are `protocol` and `lines`. The latter accepts complete CRLF-terminated fields such as `"Origin: https://dashboard.example\r\n"`. The library supplies Host, framing and WebSocket fields.
- **Dedicated server** — Call `(await ws.accept(&mut conn, &mut buf))?` on an accepted connection. It accepts any route and sends an HTTP error on a bad request. Only use this shortcut when all clients are allowed.
- **Routed server** — Use `http.read_request_head` first. Check the path, expected Host, browser Origin and any credentials before sending the upgrade. For a dashboard served from the same device, allow only its expected origin. After your checks, call `(await ws.upgrade(&mut conn, reader, &request))?` with that same HTTP reader. If validation returns `Error.Handshake`, the application can send its own HTTP rejection. Discard the old reader on success. The [ESP32-C3 simulator example](../test/ws/device/server.gyr) checks the request before answering clock queries.
- **Subprotocols** — All three calls accept one optional `protocol`, for example `"game.v1"`. When supplied, both sides must agree on that exact token. With the default empty string the server selects none. By default the server declines extensions and the client rejects unsolicited selections.
- **Compression** — Set `deflate = true` to offer or accept [permessage-deflate](ws-compression.md). Use `receive_deflated` for these sessions. Compression needs space for whole messages and starts each message with a fresh dictionary.
- **Reconnection** — [`std.ws.reconnect`](ws-reconnect.md) opens a fresh TCP or verified TLS session on retryable failures with bounded backoff, jitter and handshake deadlines. Its handler decides which subscriptions to renew. Application writes are never replayed automatically.

Host clients get fresh handshake and masking bytes from the OS. Device clients require a hardware RNG with an active entropy source. On ESP32-C3 ensure the radio or ADC entropy source is on. A missing engine or a software override gives `Error.Entropy` before the client writes a request. Servers need no randomness for WebSocket framing.

### Exchange messages and close

Keep one session per stream. `send_text` validates UTF-8. `send_binary` accepts arbitrary bytes. Both take an optional final `fragment_size` in bytes, defaulting to a single frame. Clients mask each frame with a new key and use 256 bytes of scratch space for payloads. Outgoing data stays unchanged.

`receive` reassembles fragments into the supplied buffer and checks UTF-8 across frame boundaries. Read the first `msg.len` bytes before reusing the buffer. Allow at least 125 bytes to hold every control payload. Ping gets an automatic Pong even between fragments. Standalone Pong messages return `Kind.Pong`. Pongs within a fragmented message are consumed while assembling it. Use `ping` or `pong` with an optional payload up to 125 bytes.

Call `(await ws.close(&mut conn, &mut s, 1000, "done"))?` to start closing. Continue receiving until `Kind.Close` or a deadline. An incoming Close is answered automatically. Its `msg.code` is zero when no status was sent and the buffer contains just the UTF-8 reason. An outgoing reason may use up to 123 bytes. Code zero with an empty reason sends an empty Close.

The caller closes the underlying stream after the exchange, on error or on cancellation. Set application deadlines for the handshake, idle reads and closing. A cancelled operation may have consumed part of a frame. Discard that session. An invalid local message can be corrected before sending. Once reading starts, a receive failure ends the session. Local errors such as `Busy` and `BufferTooSmall` leave the stream untouched. When possible the library sends status 1002 for protocol errors, 1007 for invalid UTF-8 and 1009 for a message exceeding the buffer. EOF without a Close is `Error.Io`.

To finish a TCP exchange when unread bytes may remain, shut down the write side and drain incoming bytes up to a deadline before closing. See the [conformance peer](../test/ws/autobahn/peer.gyr).

### Stream messages larger than RAM

`receive_chunk` returns the next piece of an uncompressed message in a nonempty buffer. Each call may return fewer bytes than fit. Check `end` even for an empty piece. It marks the final chunk of the message, including an empty final continuation. A text character can span chunks. Treat text as complete only after the final UTF-8 check. If Close interrupts the message, discard any unfinished work.

To send incrementally, call `send_chunk` once per piece with the same `Kind.Text` or `Kind.Binary` until `end` is true. Each call writes one frame. This echo loop uses a fixed amount of memory for arbitrarily large uncompressed messages.

```gyr
var chunk: [u8; 512] = [0; 512]
loop {
    let m = (await ws.receive_chunk(&mut conn, &mut s, &mut chunk))?
    match m.kind {
        ws.Kind.Close => break,
        ws.Kind.Pong => {}
        _ => (await ws.send_chunk(&mut conn, &mut s, m.kind, &chunk[0..m.len], m.end))?,
    }
}
```

Finish a streamed message before switching to whole messages in that direction. An invalid outgoing text chunk can be corrected and retried. Set application limits on total bytes and elapsed time if needed.

### Concurrent reads, writes and heartbeat

On a stream that supports a simultaneous read and write, one reader and one application sender can share a session on the same cooperative executor. Give each direction its own buffer. A second reader or data sender gets `Error.Busy`. Control frames, including automatic replies, wait for the current outgoing frame to finish. Use smaller frames to reduce that wait. Keep the session on one thread.

```gyr
use exec.full.join

let (received, sent) = await join(
    ws.receive(&mut conn, &mut s, &mut buf),
    ws.send_text(&mut conn, &mut s, "ready"),
)
```

Run `heartbeat` alongside a loop that keeps reading. In this example `exchange` is the application's async function returning `Result<(), ws.Error>` for the whole connection.

```gyr
let result: Result<(), ws.Error> = select {
    r = exchange(&mut conn, &mut s) => r,
    r = ws.heartbeat(&mut conn, &mut s, 15.s(), 45.s()) => r,
}
```

The first duration sets the Ping interval. The second limits inactivity. Each inbound read resets the deadline, including part of a frame or a Pong. Outgoing traffic alone cannot keep the session alive. Zero disables the corresponding timer. On `Error.Timeout` or cancellation, discard the session and close the transport. See the [duplex and timing tests](../test/ws/duplex.gyr).
