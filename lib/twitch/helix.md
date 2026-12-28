# Twitch API calls

Pass a [transport client](transport.md) to each call in `twitch.helix`.
Serialize requests on that client. Use a login for `user` and the resulting
user ID for `stream`, `channel` and channel actions. Identifiers are opaque
byte strings. A missing user returns `Error.NotFound`. An offline channel
returns `Ok(None)` from `stream`.

```gyr
use std.fmt
use twitch.common.Error
use twitch.helix
use twitch.transport

async fn status(c: &mut transport.Client, login: &[u8]) -> Result<(), Error> {
    let owner = (await helix.user(c, login))?
    if let Some(live) = (await helix.stream(c, &owner.id))? {
        fmt.println("{} has {} viewers", &live.title, live.viewer_count)
    } else {
        fmt.println("{} is offline", &owner.display_name)
    }
    Ok(())
}
```

## Using the complete endpoint catalog

The [catalog](src/helix/catalog.gyr) covers the 150 operations in the
[Twitch API reference](https://dev.twitch.tv/docs/api/reference/) across
29 groups as of December 2026. Each operation has a named `Endpoint` constant.
Use the name from the reference in uppercase, replacing spaces and hyphens
with underscores. For example, Get Followed Streams is
`helix.GET_FOLLOWED_STREAMS`. The catalog links each group to its source.

`helix.call` takes the client, endpoint, query pairs, JSON body bytes and
response buffer. It returns the number of bytes written. Use an empty
body for a request without JSON and `&helix.NO_PARAMS` for no query.
Supply plain values. The library encodes each pair, preserving order and
repeated keys. The following function fetches the channel's calendar
without parsing it as JSON.

```gyr
use twitch.common.Error
use twitch.helix
use twitch.transport

async fn calendar(c: &mut transport.Client, channel: &[u8], out: &mut [u8]) -> Result<usize, Error> {
    let args: [helix.Param; 1] = [("broadcaster_id", channel)]
    await helix.call(c, helix.GET_CHANNEL_ICALENDAR, &args, "", out)
}
```

For a response with a `data` array, `call_page` parses the response into
your JSON node buffer. Use `record<T>` with a built-in type or your own
projection. The original response stays available in `p.root` for fields
such as `total`, `template` and `pagination`. For a subsequent page, pass
`after = &p.cursor` while the cursor is nonempty.

```gyr
use std.encoding.json
use std.fmt
use twitch.common.Error
use twitch.helix
use twitch.transport

async fn games(c: &mut transport.Client) -> Result<(), Error> {
    let args: [helix.Param; 2] = [("name", "Chess"), ("name", "Just Chatting")]
    var buf: [u8; 8192] = [0; 8192]
    var nodes: [json.Node; 128] = [json.NODE; 128]
    let p = (await helix.call_page(c, helix.GET_GAMES, &args, &mut buf, &mut nodes))?
    for i in 0..p.data.len() {
        let game = helix.record<helix.Game>(&p, i)?
        fmt.println("{} {}", &game.id, &game.name)
    }
    Ok(())
}
```

- `helix.ENDPOINTS` enumerates the catalog. Each descriptor gives the
  method, path, query fields, top-level request body fields, access type and
  relevant OAuth scopes. A `!` marks a required field. A `+` group requires
  at least one key. A `^` group requires exactly one distinct key and may
  accept multiple values for that key. `helix.target` validates the query
  and builds the encoded path without sending a request.
- `Access.Either` allows user or app tokens. `Access.Extension` requires
  an extension JWT. `Access.Public` denotes the calendar. Treat scopes as
  a reference. Some are alternatives or belong to separate accounts, and
  EventSub grants depend on the subscription type. Check the linked Twitch
  reference before requesting permissions.
- The catalog validates required query keys, supported query names,
  cursor conflicts, JSON syntax and required top-level body fields.
  Nested values, field types, conditional requirements, grants and roles
  remain subject to Twitch's checks. For example, omitting `message_id`
  from `DELETE_CHAT_MESSAGES` clears the chat. Use `delete_message` to
  require a single message ID.
- The encoded catalog path is limited to 8192 bytes and the input JSON to
  4096 nodes. Transport errors are returned directly. On a completed
  HTTP error, inspect `c.status` and `out[0..c.received]`. Keep that data
  out of logs if it may contain private information. Use
  [transport.request](transport.md) for wire formats outside the catalog.
- The [catalog tests](tests/helix_catalog.gyr) run all 150 operations
  against a scripted transport. These are offline checks of request
  dispatch. The catalog accepts JSON for general operations and includes
  typed convenience calls for the common cases below.

## Actions

For an installed chat bot, pass the ID of the authenticated user as
`sender` and the channel owner's ID as `channel`. For a reply, pass the
[chat message ID](https://dev.twitch.tv/docs/chat/send-receive-messages)
as `reply_id`. Leave it out to send an ordinary message.

In [Shared Chat](https://dev.twitch.tv/docs/api/reference/chat/#send-chat-message),
Twitch distributes messages sent with a user token to all participating
channels. To restrict delivery to one room, use an app access token with
the required bot grants and pass `source_only = true`. This explicitly
sets `for_source_only` on the request. Omitting the option preserves
Twitch's default for the token type. Never retry a restricted send with
a user token.

```gyr
use std.fmt
use twitch.common.Error
use twitch.helix
use twitch.transport

async fn reply(c: &mut transport.Client, channel: &[u8], sender: &[u8], parent: &[u8]) -> Result<(), Error> {
    let result = (await helix.send_chat(c, channel, sender, "Pong!", parent))?
    if !result.is_sent {
        if let Some(reason) = result.drop_reason {
            fmt.println("Twitch declined the message ({})", &reason.code)
        }
        return Err(Error.Dropped)
    }
    Ok(())
}
```

The functions below all take the client first. Use the linked endpoint
references to choose scopes for the authenticated account.

| Twitch API | Gyr calls and behavior |
|---|---|
| [Users](https://dev.twitch.tv/docs/api/reference/users/) | `user` resolves a login. `user_by_id` reads a profile from its ID. |
| [Games](https://dev.twitch.tv/docs/api/reference/games/) and [videos](https://dev.twitch.tv/docs/api/reference/videos/) | `game` accepts a game name. `video` accepts a video ID. |
| [Streams](https://dev.twitch.tv/docs/api/reference/streams/) and [raids](https://dev.twitch.tv/docs/api/reference/raids/) | `stream` looks up live status. `marker` adds a marker with an optional description. `start_raid` takes the source and destination broadcaster IDs. `cancel_raid` takes the source ID. |
| [Whispers](https://dev.twitch.tv/docs/api/reference/whispers/) | `whisper` takes sender ID, recipient ID and up to 500 characters. A successful response does not guarantee delivery. |
| [Channels](https://dev.twitch.tv/docs/api/reference/channels/) | `channel` reads channel information. `modify_channel(c, id, title = Some("Live"))` updates only the title. Pass `game_id = Some("")` to clear the game. |
| [Chat](https://dev.twitch.tv/docs/api/reference/chat/) | `send_chat`, `announce`, `pin_message`, `unpin_message`, `shoutout`, `shared_chat`, `chat_setting`. `ChatSetting.Slow(Some(10))` sets a ten-second delay. `Slow(None)` disables it. `Followers` uses minutes. |
| [Moderation](https://dev.twitch.tv/docs/api/reference/moderation/) | `warn`, `ban`, `timeout`, `unban` and `delete_message` take channel ID, moderator ID and target ID. Timeouts require a positive number of seconds. `automod` takes moderator ID, held message ID and `AutoMod.Allow` or `AutoMod.Deny`. |
| [Clips](https://dev.twitch.tv/docs/api/reference/clips/) | `create_clip` starts processing the clip and returns its ID and edit URL. |
| [Channel points](https://dev.twitch.tv/docs/api/reference/channel-points/) | `create_reward` takes channel ID, title and cost. A nonempty prompt requires viewer input. `update_redemption` takes channel ID, reward ID, redemption ID and `RedemptionStatus.Fulfilled` or `Canceled`. |
| [Polls](https://dev.twitch.tv/docs/api/reference/polls/) | `create_poll` takes channel ID, title, 2–5 choices and duration in seconds. Use `end_poll` with `PollEnd.Terminate` or `Archive`. |
| [Predictions](https://dev.twitch.tv/docs/api/reference/predictions/) | `create_prediction` takes channel ID, title, 2–10 outcomes and duration in seconds. Use `end_prediction` with `PredictionEnd.Lock`, `Cancel` or `Resolve(winning_outcome_id)`. |

`follower(c, channel, user_id)` returns `Some(Follower)` with a
`followed_at` timestamp when Twitch supplies a matching follower.
[Get Channel Followers](https://dev.twitch.tv/docs/api/reference/channels/#get-channel-followers)
can return an empty array if the caller lacks `moderator:read:followers`
or the broadcaster or moderator role. Check permissions before interpreting
`None` as evidence that the viewer does not follow the channel.

Other useful types for `record<T>` include `ChannelUser` for chatters, VIPs
and moderators, `FollowedChannel`, `Subscription` and `Emote`. See the
[record definitions](src/helix/resources.gyr) for the returned fields.

The [scripted request tests](tests/helix.gyr) exercise typed calls offline,
including the exact JSON for replies and the difference between a temporary
timeout and a permanent ban.

## Pagination and storage

Fetch one page with `list`. Use `Collection.Clips`, `Polls` or `Predictions`
and decode records as `Clip`, `Poll` or `Prediction` respectively. Use
`rewards(c, channel, out, nodes)` for the unpaginated list of `Reward` records.

```gyr
use std.encoding.json
use std.fmt
use twitch.common.Error
use twitch.helix
use twitch.transport

async fn clips(c: &mut transport.Client, channel: &[u8]) -> Result<(), Error> {
    var buf: [u8; 32768] = [0; 32768]
    var nodes: [json.Node; 1024] = [json.NODE; 1024]
    var cursor: [u8; ..1024] = []
    loop {
        let p = (await helix.list(c, helix.Collection.Clips, channel, &mut buf, &mut nodes, &cursor))?
        for i in 0..p.data.len() {
            let item = helix.record<helix.Clip>(&p, i)?
            fmt.println("{} ({})", &item.title, &item.url)
        }
        if p.cursor.len() == 0 { break }
        cursor = p.cursor
    }
    Ok(())
}
```

`Page.root` and `Page.data` borrow the response and JSON nodes until either is reused.
The cursor and all built-in Helix record types own their fields. Pass the cursor
unchanged. The library encodes it for the next request. The default
`first` is 10. Reduce it or supply larger buffers if a page returns
`Error.Limit`. The library also returns that error for an oversized field
or a cursor over 1024 bytes. Unknown object members are ignored.

Typed calls use a 4096-byte path buffer or the catalog path limit.
They allow an 8192-byte JSON body and a 16384-byte response with 512 JSON nodes. Final prediction
responses can include ranked predictor lists and allow 65536 bytes and
4096 nodes. Use `transport.request` with caller-provided storage and
`helix.page` for larger responses or additional endpoints. A timeout or
decode error after a write leaves its outcome uncertain. Check Twitch
state before issuing that action again.
