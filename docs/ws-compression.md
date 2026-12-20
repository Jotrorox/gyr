# WebSocket compression

Use [permessage-deflate](https://www.rfc-editor.org/rfc/rfc7692#section-7) when both peers benefit from smaller text or binary messages. The codec is Gyr's `std.encoding.flate`. Compression is optional and disabled by default.

## Negotiation

Pass `deflate = true` to `ws.connect`, `ws.accept` or `ws.upgrade`. Check `ws.negotiated_deflate(&s)` to see whether negotiation succeeded. The compressed message helpers work even if the peer declined.

Each message starts with a fresh dictionary. The server selects `server_no_context_takeover` and `client_no_context_takeover` and accepts the browser's optional `client_max_window_bits` hint. It declines offers with unknown, duplicate or invalid parameters. Both roles honor negotiated outgoing windows from 8 through 15 bits. The client requires `server_no_context_takeover` in a compression reply. Its own compressor resets even if the server leaves that choice to the client.

## Echo one message

This snippet runs inside an async function returning `Result<(), ws.Error>` with a connected `conn`. It allows up to 4096 encoded payload bytes and 16384 decoded bytes.

```gyr
use std.encoding.flate
use std.ws

var wire: [u8; 4096] = [0; 4096]
var s = (await ws.accept(&mut conn, &mut wire, deflate = true))?
var z: flate.Deflater<1024> = flate.Deflater.new()
var data: [u8; >..] = []
let msg = (await ws.receive_deflated(&mut conn, &mut s, &mut wire, &mut data, 16384))?
if msg.kind == ws.Kind.Text || msg.kind == ws.Kind.Binary {
    (await ws.send_deflated(&mut conn, &mut s, msg.kind, &data, &mut z))?
}
```

- `receive_deflated` handles both compressed and ordinary messages and the usual control frames. Use it throughout a session with negotiated compression. `receive` and `receive_chunk` reject compressed frames. This codec works on whole messages.
- The wire buffer holds the assembled payload, which can be larger than the original data. It can reuse the HTTP head buffer. The output data stack receives at most `limit` additional bytes. `msg.len` gives the number appended and `msg.compressed` reports whether the peer used compression. Start with a fresh output stack for each message or account for its previous length. Discard partial output on error.
- The decoder checks text after inflation. A bad stream ends the session with a protocol error, invalid UTF-8 produces close 1007, and exceeding either limit produces close 1009.
- `send_deflated` takes `Kind.Text` or `Kind.Binary`. Its optional final argument limits the number of compressed bytes in each frame. Compression occurs before fragmentation. Only the first frame carries RSV1. Ordinary `send_text` and `send_binary` remain available for individual messages.
- Provide one `flate.Deflater<W>` per active sender. Choose a power of two from 256 through 32768 for `W`. Negotiation can reduce the active window below `W` without needing different tables. The match tables occupy about `6 * W + 2048` bytes. The sender also uses a temporary data stack for the encoded message. Budget for that stack alongside any live input or output. The decoder uses the appended output as its history window.

Avoid compressing secrets together with data controlled by a peer. Even over TLS, compressed sizes may reveal information. See [RFC 7692 security considerations](https://www.rfc-editor.org/rfc/rfc7692#section-8).
