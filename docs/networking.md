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

The host loader reads standard Linux PEM paths, macOS Security framework anchors or the Windows ROOT store. Gyr verifies the supplied chain itself. It checks signatures, validity dates, CA constraints, path lengths and key usage. It rejects unsupported critical extensions. It does not evaluate revocation or reproduce the platform's trust policies.

`tls.connect` reads the host wall clock. On devices, use `tls.connect_at(stream, &cfg, unix_seconds, "http/1.1")` with trusted UTC time. Verification fails without a clock. Supply secure entropy for the device's random generator.

The optional final argument to `connect`, `connect_at`, `connect_p256` and `accept` specifies one ALPN protocol. Check `tls.negotiated(&conn)` before using a protocol that requires explicit negotiation. The peer may omit ALPN.

`tls.connect` and `tls.connect_at` offer X25519 for key exchange. For a server requiring secp256r1, such as a [PostgreSQL](../lib/postgres/README.md) server configured with `ssl_ecdh_curve = 'prime256v1'`, use `tls.connect_p256(stream, &cfg)`. It offers P-256 and applies the same certificate checks.

The [TLS 1.3](https://www.rfc-editor.org/rfc/rfc8446) implementation uses SHA-256 with ChaCha20-Poly1305 or AES-128-GCM. Servers sign with Ed25519 or P-256. Clients also verify P-384/SHA-384 and RSA with exponent 65537 and full-width 2048–4096-bit moduli in 32-bit increments. RSA supports PKCS#1 v1.5/SHA-256 certificate signatures and PSS/SHA-256 handshake signatures. The software AES implementation uses key-dependent table lookups and is vulnerable to timing side channels. This implementation has not received an independent security audit.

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

Drain the body before reading the next head. The reader handles content lengths, chunked coding with trailers, and responses delimited by close. Each chunk size or trailer line is limited to 512 bytes. For a bounded collection on Tier 1+, `collect_body(&mut conn, &mut r, &mut data, limit)` appends to a `[u8; >..]` data stack. After a 101 upgrade use `read_raw` with the same reader to recover bytes already received. Applications handle WebSocket frames and SSE events.

The buffered `read_request` and `read_response` APIs still take a `[u8; ..N]`. Allow `http.trailer(N)` bytes for bookkeeping, four bytes up to 65,535 and eight above.

For custom headers, pass complete CRLF-terminated lines as the final argument to `request`, `respond` or `begin_chunked`. The compact response writers take trusted header bytes and fit the complete head into 128 bytes. Use `request_head` or `response_head` to validate custom lines, report errors and stream larger header sets. The writer owns Host and message framing. Keep untrusted control characters out of the host, path and content type.

```gyr
(await http.response_head(&mut conn, 200, "text/event-stream", "Cache-Control: no-cache\r\n", None))?
await http.chunk(&mut conn, "data: ready\n\n")
await http.end_chunked(&mut conn)
```

With `None`, send one or more chunks and finish with `end_chunked`. With `Some(n)`, write exactly `n` bytes directly to the stream. The same choice applies to uploads through `request_head`.
