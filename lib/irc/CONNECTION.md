# Connecting to IRC

## Host lookup

`await irc.connect(&cfg)` resolves the server with the operating system resolver on a worker thread. The connection deadline includes DNS, TCP, TLS and registration. The client tries up to 16 addresses in resolver order. A caller that already knows an address can use `address = Some(ip)`. The original hostname still determines SNI and certificate verification.

To resolve separately, use `await resolver.lookup(host, &mut addresses)` from `irc.resolver`. Set an external deadline with `exec.full.with_timeout` when needed. Up to eight lookups can run concurrently in a process, subject to the host's available Gyr thread slots. Slot exhaustion and lookup failures return `net.Error.NoRoute`, which the hosted IRC client maps to `irc.Error.Io`. Cancellation releases the caller immediately. A pending system lookup finishes on its worker, and the next lookup or poll reclaims that slot. Workers only receive the hostname and an internal slot index.

## Authentication

The hosted client verifies TLS before registration. With a caller-supplied transport, set `session.config(..., verified = true)` only after verifying the peer. Keep the configuration and all credential slices alive until registration finishes. Reconnection needs those slices for its entire lifetime.

| Method | Configuration arguments |
| --- | --- |
| Guest | Omit account and secret |
| PLAIN | `account = user, secret = password` |
| EXTERNAL | `identity = Some(id), sasl = irc.Sasl.External` and an optional authorization identity in `account`. The original `external = true` still works. |
| SCRAM-SHA-256 | `account = user, secret = password, sasl = irc.Sasl.ScramSha256` |
| OAUTHBEARER | `secret = access_token, sasl = irc.Sasl.OAuthBearer` and an optional authorization identity in `account` |

```gyr
let cfg = irc.config("irc.example.org", "bot", account = user, secret = password,
    sasl = irc.Sasl.ScramSha256)
var c = (await irc.connect(&cfg))?
```

The client requests exactly the selected mechanism. An unsupported mechanism, authentication failure, or early welcome aborts registration. The separate `password` argument is for the IRC server's PASS command.

- [SCRAM-SHA-256](https://www.rfc-editor.org/rfc/rfc7677.html) uses a fresh random nonce, accepts 4,096 to 65,536 iterations and checks the server signature before completing [IRC SASL](https://ircv3.net/specs/extensions/sasl-3.1). The client supports printable ASCII credentials. It rejects credentials needing Unicode SASLprep. The password derivation runs synchronously during one registration step.
- [OAUTHBEARER](https://datatracker.ietf.org/doc/html/rfc7628) takes an existing bearer token without the `Bearer` prefix. The application obtains and refreshes the token. Authorization identities support printable ASCII.
- Each decoded SASL payload is limited to 1,024 bytes. The session handles 400-character IRC chunks, including the final empty chunk for exact multiples.

## Bouncers

For [soju-compatible bouncers](https://github.com/emersion/soju/blob/master/doc/ext/bouncer-networks.md), use a separate TLS connection per upstream network. Supply the bouncer's hostname, credentials and a network ID from its network list.

```gyr
let cfg = irc.config("bouncer.example.org", "bot", account = user, secret = password,
    bouncer_network = "42", capabilities = session.CHAT_CAPS)
var c = (await irc.connect(&cfg))?
```

Selecting a network requires SASL and `soju.im/bouncer-networks`. The client sends `BOUNCER BIND` after authentication and before `CAP END`. A rejected bind or a conflicting `BOUNCER_NETID` in a later 005 causes a registration error. `c.state.protocol.bouncer_network()` returns the requested or advertised ID. For bouncers that select a network through the username, supply the qualified account name in `account` and omit `bouncer_network`.

To discover networks, open a control connection without a network ID and pass `required = "batch soju.im/bouncer-networks"`. Call `(await c.list_networks())?` and process `soju.im/bouncer-networks` batches in the event loop. Add `soju.im/bouncer-networks-notify` to receive the initial list and subsequent changes automatically.

```gyr
let raw = ev.raw()
if let Some(row) = bouncer.network(&raw) {
    // row.id identifies the record. row.removed means delete it.
    if let Some(value) = row.attribute("name") {
        let n = wire.unescape(value, &mut buf)?
        // Copy the decoded name before reusing buf.
    }
}
```

Import `irc.bouncer` and `irc.wire` for that example. The attribute buffer must be separate from the event's receive buffer. Attribute updates may be partial. A missing key leaves that property unchanged and an empty value clears it. Treat attributes as private, since a bouncer can include upstream connection credentials.
