# Reconnecting a WebSocket client

Use `std.ws.reconnect` in an async task on the full executor. The runner opens a new connection, calls your handler once per successful upgrade and closes that transport when the handler returns. Keep state that should survive a disconnect in the handler. For example, a dashboard can subscribe again on each connection and retain the count of updates it has seen.

```gyr
use net
use std.ws
use std.ws.reconnect

struct Cache { updates: u32 }

async fn opened(c: &mut Cache, stream: &mut net.TcpStream, session: &mut ws.Session) -> Result<(), ws.Error> {
    (await ws.send_text(stream, session, "subscribe"))?
    var buf: [u8; 1024] = [0; 1024]
    loop {
        let msg = (await ws.receive(stream, session, &mut buf))?
        if msg.kind == ws.Kind.Close { return Ok(()) }
        if msg.kind == ws.Kind.Text { c.updates +%= 1 }
    }
}

async fn watch(cache: &mut Cache) -> Result<(), ws.Error> {
    var head: [u8; 1024] = [0; 1024]
    let ep = reconnect.endpoint("device.example", 8080, "/readings")
    let p = reconnect.policy(max_retries = 4, initial_ms = 250, ceiling_ms = 4000)
    await reconnect.run(cache, &ep, &mut head, p)
}
```

Return `Ok(())` to stop, for example after receiving a clean Close. Only `ws.Error.Io` and `ws.Error.Timeout` trigger another attempt. The last error is returned when the retry budget runs out. The runner sends the opening request again, including its optional headers. It never replays application data. A failed write may have reached the server. Use application acknowledgements or sequence numbers to decide what to resend.

Pass the unbracketed hostname, port and path to `reconnect.endpoint`. The remaining optional arguments are `protocol`, `lines`, `deflate` and `address`. For example, `address = Some(net.IpAddr.V4([10, 0, 0, 2]))` skips DNS while retaining the name for HTTP and TLS. Otherwise each attempt resolves the name again. See [message compression](ws-compression.md) before enabling `deflate`.

## Retry policy

`reconnect.policy()` uses the following defaults. The initial attempt is immediate.

| Setting | Default | Effect |
| --- | ---: | --- |
| `max_retries` | 6 | Extra attempts across one run, including drops after successful upgrades. Zero allows one connection attempt. |
| `initial_ms` | 500 | First delay before jitter. The delay doubles after each retry. |
| `ceiling_ms` | 30000 | Upper bound even on the first delay. |
| `jitter` | true | Wait for a random duration from half the delay, rounded up, through the full delay. |
| `handshake_ms` | 10000 | Deadline per TLS handshake and per HTTP upgrade. Zero disables these deadlines. DNS and TCP use the underlying network timeouts. |

An established session uses the handler's own heartbeat and inactivity policy. For another transport, create `var retry = reconnect.backoff(p)`. After a retryable failure, close the old connection, call `await retry.pause()` and dial again only when it returns true. For a custom scheduler, `retry.next_delay(draw)` consumes one retry and returns the delay in milliseconds, or `None` on exhaustion. Supply a random `u32` for `draw` when jitter is enabled.

## Secure connections

Enable [TLS](networking.md#verifying-a-tls-server), import `std.ws.reconnect.secure`, and use `tls.Conn<net.TcpStream>` for your handler's stream type. Pass a nonempty DNS name and trusted concatenated DER certificates. On a host call `await secure.run(cache, &ep, &mut head, p, anchors)` with port 443 for the default HTTPS service. Each connection verifies the certificate chain and hostname. Certificate and protocol failures end the run.

On a device, pass a trusted clock to `secure.run_with_clock(cache, &ep, &mut head, p, anchors, &clock)`. Its `fn unix_seconds(clock: &Clock) -> Option<i64>` must return `Some(current_utc_seconds)` on each attempt. The `None` fallback needs a host clock. Secure and plaintext clients both require an active source of entropy on devices.

The [TCP loopback test](../test/ws/reconnect/retry.gyr) exercises connection loss, retry exhaustion, HTTP refusal and a stalled upgrade. The [TLS test](../test/ws/reconnect/secure/retry.gyr) exercises a stalled TLS handshake, certificate verification and a fresh secure connection after a drop.
