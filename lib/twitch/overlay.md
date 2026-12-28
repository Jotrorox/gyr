# Chat and alert views

Use `twitch.overlay` to feed decoded [events](events.md) into a game, GUI or broadcast overlay. The view owns the rows, emote ranges and pending alerts. Callers can reuse the receive buffer immediately after `overlay.apply` returns.

```gyr
use twitch.emotes
use twitch.events
use twitch.mock
use twitch.overlay

#[test]
fn chat_and_alert() {
    var sim = mock.simulator("bot")
    var view = overlay.view(5000)
    let msg = mock.receive(&mut sim, "mika", "hello").unwrap()
    overlay.apply(&mut view, &emotes.EMPTY, events.Event.Chat(msg), 0).unwrap()
    let raid = mock.raid(&mut sim, "nova", 42).unwrap()
    overlay.apply(&mut view, &emotes.EMPTY, raid, 100).unwrap()
    assert(view.rows.len() == 1)
    assert(overlay.current(&mut view, 100).unwrap().amount == 42)
    assert(overlay.current(&mut view, 5100).is_none())
}
```

The [native example](../../examples/twitch_overlay/src/main.gyr) handles window input alongside `live.next`, drains the inbox with `live.poll` and uses `os.clock.monotonic_us() / 1000` for timestamps. Its [image loader](../../examples/twitch_overlay/src/images.gyr) fetches emotes independently of the WebSocket reader.

## Chat

- Pass an [emote catalog](emotes.md) to `overlay.apply`. Use `&emotes.EMPTY` to match Twitch fragments alone. Use `overlay.row` to build one owned row without a view.
- The ring holds the newest 32 messages in arrival order. Row fields include the message ID, author ID, name, text, color, role and emote matches. Render the original text for missing images, malformed fragments or hits beyond the match limit.
- Apply `channel.chat.message_delete`, `channel.chat.clear_user_messages` and `channel.chat.clear` events to remove the matching rows. Call `view.rows.clear()` after a gap or overflow if a missed moderation event could leave stale messages visible.

## Alerts

`overlay.alert` converts follows, raids, subscriptions, resubscriptions, gifts, cheers and reward redemptions into owned alerts. Anonymous gifts and cheers hide the sender. Each alert has a kind, name, amount and optional reward title. Render those fields yourself or write a short English caption with `overlay.caption`.

`overlay.view()` shows alerts in arrival order for six seconds each. Pass another duration in milliseconds, or zero to disable alerts. Up to eight alerts fit, including the current one. Further arrivals increment `view.dropped`. Call `overlay.current(&mut view, now_ms)` before drawing to expire old alerts. Schedule another redraw at `view.expires_ms` if it is nonzero.
