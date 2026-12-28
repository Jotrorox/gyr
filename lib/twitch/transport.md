# Twitch HTTPS requests

`transport.client(client_id, token, anchors)` borrows all three byte
slices. Pass the access token without a prefix and the exact DER slice
returned by [loading the system roots](../../docs/networking.md#verifying-a-tls-server).
Keep those buffers alive through every call. Never log the client or an
OAuth request or response.

Use the typed Helix and OAuth functions for ordinary calls. For an endpoint
without a wrapper, supply the encoded path and a response buffer.

```gyr
use std.http
use twitch.common.Error
use twitch.transport

async fn games(c: &mut transport.Client, out: &mut [u8]) -> Result<usize, Error> {
    await transport.request(c, http.Get, "/helix/games/top?first=10", "", out)
}
```

On success, parse `out[0..n]`. By default, each request opens a verified TLS connection
to `api.twitch.tv`, sends the client ID and bearer token, then closes the
connection. `transport.oauth` accepts form data for `id.twitch.tv` and
sends the bearer token only for [token validation](https://dev.twitch.tv/docs/authentication/validate-tokens/).
Neither call follows redirects or replays writes. A timeout after sending
a message leaves its delivery uncertain.

- `timeout_ms` defaults to 15000 and must be positive. The deadline covers
  the asynchronous connect, TLS handshake, request and response. Host DNS
  resolution can still block the executor.
- An encoded path can use up to 8192 bytes. The buffer for custom request
  headers holds 4096 bytes and the response head can use 16384 bytes.
  Oversized responses return `Error.Limit`. Discard partial data.
- `status` holds the HTTP status, or zero when no response head arrived.
  On a completed HTTP error, `out[0..c.received]` contains the response
  body. Handle 401, 403, 404 and 429 as `Unauthorized`, `Forbidden`,
  `NotFound` and `RateLimited`. Other non-2xx statuses return `Http(code)`.
- Each client tracks the [Helix rate limit](https://dev.twitch.tv/docs/api/guide/#twitch-rate-limits)
  in `c.limit` and the [send chat message bucket](https://dev.twitch.tv/docs/chat/#rate-limits)
  in `c.chat_limit`. When the server reports zero remaining points and a
  future reset, requests for that bucket return `Error.RateLimited` locally
  until `reset` (Unix seconds). Chat posting rules and channel-specific
  throttling apply separately.

Serialize requests per client. For concurrent work, `transport.fork(&c)`
copies the settings and current limits and starts with empty response
metadata. Each copy borrows the same credential buffers. Coordinate token
rotation and rate limits across workers. Set `[memory]` in the application
manifest to accommodate all simultaneous HTTPS and WebSocket connections,
including overlap during EventSub migration.

## Keep a Helix connection open

For several calls in sequence, open a verified connection and borrow it
with `transport.connected`. The client returned by `connected` has its
own rate limits and response metadata. Keep the configuration and trust
anchors alive until you close the connection. Group the calls in a helper
so you can close the connection even when a request fails.

```gyr
use twitch.common.Error
use twitch.helix
use twitch.transport

async fn lookup(c: &mut transport.Client, login: &[u8]) -> Result<bool, Error> {
    let owner = (await helix.user(c, login))?
    let stream = (await helix.stream(c, &owner.id))?
    Ok(stream.is_some())
}

async fn online(c: &transport.Client, login: &[u8]) -> Result<bool, Error> {
    let cfg = transport.config(c)
    var link = (await transport.open(&cfg))?
    var api = transport.connected(c, &mut link)
    let result = await lookup(&mut api, login)
    transport.close(link)
    result
}
```

Check `transport.reusable(&link)` before continuing after an error.
A fully received HTTP error can leave the connection usable. A partial
transfer, timeout or server-requested close retires it. Further calls on
a retired connection return `Error.Closed`. Close it and open a fresh one
for future work. Requests are never replayed automatically. OAuth calls
and clients created with `transport.fork` use independent connections.

## Offline tests

`transport.script(&mut c, &replies)` replaces the network for
`request` and `oauth`. Supply a slice of `transport.Response { status, body }`
and keep it alive until the test finishes. The next call after exhaustion
returns `Error.Closed`. To verify one outgoing request, set
`transport.expect(&mut c, method, path, body)` first. A mismatch returns
`Error.Protocol` without consuming a reply. Forks advance independent
copies of the script cursor.

Use `transport.exchange` to test the HTTP headers and framing with
`std.test.pipe` and synthetic credentials. This lower-level call writes
directly to the supplied stream. Its caller owns verification, timeouts
and closing the stream. For persistent Helix exchanges, use one
`var state = transport.session()` per stream and pass
`reuse = Some(&mut state)` on every exchange. The session keeps any
bytes read ahead. Stop when `transport.ready(&state)` is false.
See the [transport tests](tests/transport.gyr).

## External HTTPS services

`transport.public_get(host, path, anchors, out)` and
`transport.post_json(host, path, anchors, body, out, bearer = "")` open
separate verified TLS connections on port 443. They take no Twitch client,
share no connection state and never follow redirects. Use a DNS hostname
without scheme, port or credentials, an origin-form path and a trusted
root bundle. The default `timeout_ms` is 15000. Both return the response
length in the supplied buffer or a protocol, HTTP or limit error.

Select hosts and paths from trusted configuration. The [emote module](emotes.md)
restricts its provider URLs. The [text provider](ai.md) accepts an explicit
application-configured host and a key belonging only to that provider.
The public Helix schedule calendar GET also omits Twitch credentials.
