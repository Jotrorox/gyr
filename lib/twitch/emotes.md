# Emote catalogs

Use `twitch.emotes` to resolve emote codes, preserve the original message and fetch image bytes separately. Twitch supplies the ID for a native emote in a [chat fragment](https://dev.twitch.tv/docs/chat/send-receive-messages/). You can resolve those IDs with an empty catalog. Add global and channel catalogs for plain text and other providers.

## Match a message

```gyr
use std.encoding.json
use std.str
use twitch.emotes

#[test]
fn match_code() {
    var catalog = emotes.EMPTY
    var nodes = [json.NODE; 64]
    let fixture: &[u8] = "[{\"id\":\"abc\",\"code\":\"Wave\"}]"
    let _ = emotes.decode(&mut catalog, emotes.Provider.BTTV, false, fixture, &mut nodes).unwrap()
    let text: &[u8] = "hello Wave"
    let matches = emotes.match_text(&catalog, text)
    let hit = matches.spans[0]
    assert(str.eq(&text[hit.start..hit.end], "Wave"))
    let image = emotes.image(&hit.key).unwrap()
    assert(str.eq(image.host, "cdn.betterttv.net"))
}
```

For an EventSub `chat.Message`, call `emotes.match_chat(&catalog, &msg)`. Explicit Twitch fragments take precedence over a catalog match. The matcher skips mentions, cheers and unknown fragments. It checks each fragment against the unescaped message before calculating offsets. A mismatch returns `Error.Protocol`. Both matchers use half-open UTF-8 byte ranges and store at most 32 hits. A true `truncated` flag means additional codes can be displayed as plain text.

Code lookup is case-sensitive and requires a complete word delimited by ASCII whitespace. Channel codes take precedence over globals. Within either group, the order is Twitch, 7TV, BetterTTV and FrankerFaceZ. Later entries win ties. Use one catalog per channel.

## Fetch and refresh

Pass a numeric Twitch broadcaster ID to `emotes.fetch`, or an empty string for global emotes. Use `emotes.source` to inspect the endpoint. The caller supplies the response bytes and JSON nodes. Both can be reused as soon as the call returns.

```gyr
use std.encoding.json
use twitch.common.Error
use twitch.emotes
use twitch.transport

async fn load(c: &mut transport.Client, id: &[u8], catalog: &mut emotes.Catalog,
    body: &mut [u8], nodes: &mut [json.Node]) -> Result<(), Error> {
    let _ = (await emotes.fetch(catalog, c, emotes.Provider.Twitch, id, body, nodes))?
    let _ = (await emotes.fetch(catalog, c, emotes.Provider.FFZ, id, body, nodes))?
    Ok(())
}
```

| Provider | Catalog input | Image selection |
|---|---|---|
| [Twitch](https://dev.twitch.tv/docs/api/reference/chat/) | Helix channel or global chat emotes | Static image on the dark theme |
| [7TV](https://github.com/SevenTV/SevenTV/tree/main/apps/api/src/http/v3/rest) | Active channel set or global set, preserving aliases | Advertised 1x PNG when available, otherwise WebP |
| [BetterTTV](https://betterttv.com/developers) | Channel and shared emotes, or global emotes | 1x PNG, including still frames of animated emotes |
| [FrankerFaceZ](https://github.com/FrankerFaceZ/FrankerFaceZ) | Room set or default global sets | 1x emote image |

Only the Helix call sends Twitch credentials. Enable third-party requests deliberately. They disclose the requested channel ID to that provider. Image URLs are built from validated IDs and fixed CDN hosts. A scripted client rejects external network calls. Use `emotes.decode` on a fixture for offline tests.

The catalog holds 2,048 owned entries, including shadowed codes. IDs fit 96 bytes and codes fit 128. Each successful fetch or decode appends its rows. Failed batches leave the previous catalog intact. Call `emotes.clear` before rebuilding, or build a replacement and swap it in when complete. The [native overlay](../../examples/twitch_overlay/src/images.gyr) reserves 2 MiB of response bytes and 131,072 JSON nodes and handles each provider failure independently.

Use `emotes.image(&hit.key)` for the host and path. Call `await emotes.download(&hit.key, anchors, &mut bytes)` for an unauthenticated HTTPS fetch into a bounded buffer. Check the returned byte count and validate the image before displaying it. The SDK returns encoded bytes and does not require a graphics library.
