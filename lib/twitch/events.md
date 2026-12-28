# Chat and notification payloads

Use `twitch.events` to decode a notification from a verified webhook, a
WebSocket envelope or a [test fixture](tests/events.json). Pass the
subscription type and the inner `event` object to `events.decode`. WebSocket
consumers using `live.next` or `live.poll` already receive this result inside
`live.Update.Notification`.

```gyr
use std.encoding.json
use std.fmt
use twitch.chat
use twitch.common.Error
use twitch.events

fn display(kind: &[u8], data: json.Value) -> Result<(), Error> {
    match events.decode(kind, data)? {
        events.Event.Chat(m) => {
            fmt.println("{} says {}", &m.display_name, &m.text)
            var it = m.fragments.iter()
            while let Some(item) = it.next() {
                let part = chat.fragment(item)?
                match part.kind {
                    chat.Kind.Emote(e) => fmt.println("Emote {} ({})", &part.text, e.id),
                    _ => {}
                }
            }
        }
        events.Event.Raid(r) => fmt.println("{} viewers arrived", r.viewers),
        events.Event.Redeem(r) => fmt.println("{} redeemed {}", &r.user_name, &r.reward.title),
        events.Event.Unknown(raw) => fmt.println("New event {}", raw.kind),
        _ => {}
    }
    Ok(())
}
```

Use `events.channel_id(&event)` to route a typed event to its receiving
channel. For raids this is the destination. For shared chat it is the
receiving room, even when the message originated elsewhere. An unknown
event type or an empty ID returns `None`. The ID borrows the input bytes.
Check your channel allowlist and any shared-chat policy before acting.

## Keep data for the next frame

A `json.Value` references both the original JSON bytes and the parser's node
array. Every decoded notification can contain views of this storage. Finish
using them before reusing either buffer. `Unknown` also borrows the type
string. With `live`, keep the delivery buffer unchanged until you have copied
what you need. A new message in the queue does not change it.

The chat fields `m.display_name` and `m.text` contain unescaped UTF-8 bytes.
Assign them by value to your own `[u8; ..chat.NAME_MAX]` and
`[u8; ..chat.TEXT_MAX]` fields to keep them. The limits are 256 and 2048 bytes
respectively. Copy identifiers and logins separately to keep them beyond
the buffer's lifetime. They are opaque slices. An overlong decoded field
returns `Error.Limit`. Missing required fields or a value of the wrong type
return `Error.Json`.

## Read chat metadata

- `m.id` identifies the message for replies and deletion. The envelope's
  message ID identifies a delivery for deduplication.
- `m.channel_id` identifies the receiving room. In shared chat,
  `m.source_channel_id` can identify a different room. `chat.is_broadcaster`
  compares the author and receiving broadcaster IDs. `chat.is_moderator`,
  `chat.is_subscriber` and `chat.is_vip` check the receiving room's badges.
- `chat.badge(item)` reads one element of `m.badges`. `chat.reply(&m)` returns
  the optional parent and thread information. `m.bits` is zero for a message
  without a cheer. `m.reward_id` is optional.
- `chat.fragment(item)` reads one element of `m.fragments`. Its `text` is
  available for every kind, including unknown kinds. Inspect `kind` for text,
  emotes, mentions, cheermotes and GIFs. Decoding children on demand keeps
  storage independent of the number of fragments.

See Twitch's [chat payload reference](https://dev.twitch.tv/docs/eventsub/reference/chat)
for details on the sending and receiving rooms, reply metadata and fragments.

## Other events

The [event enum](src/events/events.gyr) includes follows, raids, starts and
ends of subscriptions, resubscription notices, gifts, cheers, custom reward
redemptions and their updates, stream and channel changes, chat deletion and
clearing, bans and unbans. Anonymous cheers and gifts can have no user ID,
login or display name. Polls and predictions carry a `phase`. Iterate their
`choices` or `outcomes` arrays and decode each element with `events.choice`
or `events.outcome`. Some counters are absent when voting begins.

An unsupported subscription type yields `Event.Unknown(raw)` with its type
string and original object. For fields outside the typed subset, keep the
event object from the [EventSub envelope](eventsub.md) and read the fields
with `json.Value`. Check the [Twitch EventSub reference](https://dev.twitch.tv/docs/eventsub/reference/)
for available fields, subscription versions and authorization.

## Announce raids and subscriptions in chat

Subscribe to `eventsub.chat(channel_id, user_id, "channel.chat.notification")`
and match `events.Event.ChatNotification(n)`. Inspect `n.kind` for `Sub`,
`Resub`, `Raid`, `Gift`, `CommunityGift`, `Upgrade` or `Other`. A community
gift can generate a separate notice for each recipient. To thank the gifter
once, announce the community notice and skip gifts carrying a
`community_gift_id`. The [Sachiko announcer](../../examples/sachiko/src/alerts/alerts.gyr)
also handles anonymous senders and gifts continued as paid subscriptions.
