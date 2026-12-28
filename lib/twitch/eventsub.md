# Twitch EventSub

To listen from a local application, pass an array of subscriptions to
`twitch.live`. Keep the referenced IDs alive through the listener's lifetime,
including reconnects. A chat subscription uses the channel owner's ID and
the user ID validated from the access token.

```gyr
use twitch.eventsub

fn topics(channel: &[u8], user: &[u8]) -> [eventsub.Subscription; 3] {
    [
        eventsub.chat(channel, user),
        eventsub.stream_online(channel),
        eventsub.stream_offline(channel),
    ]
}
```

Other helpers include `follow(channel, moderator)` for version 2 follows,
`raid(channel)` for incoming raids and `redeem(channel, reward_id)` for
custom reward redemptions. Omit the reward ID to receive all custom
redemptions. `channel(kind, channel_id, version = "1")` works for topics
that need only a broadcaster ID. To describe other topics, start with
`subscription(kind, version)` and call `condition(&mut sub, key, value)?`
for each string field. Up to eight distinct fields fit. Twitch checks the
[permissions and conditions for each subscription](https://dev.twitch.tv/docs/eventsub/manage-subscriptions/).

## Create, list and delete

Use `subscribe` directly when managing your own transport. The local
listener creates its own subscriptions. For a WebSocket, use a user token
and `Destination.WebSocket(session_id)` from the welcome message. For
hosted delivery use an app token after obtaining any required user grants.
Choose `Destination.Conduit(id)` for a configured conduit or supply an
HTTPS callback and a 10–100 byte ASCII secret for a webhook.
[Subscription API](https://dev.twitch.tv/docs/api/reference/eventsub/)

```gyr
use twitch.common.Error
use twitch.eventsub
use twitch.transport

async fn watch_raids(c: &mut transport.Client, channel: &[u8], callback: &[u8], secret: &[u8]) -> Result<eventsub.Created, Error> {
    let sub = eventsub.raid(channel)
    let dest = eventsub.Destination.Webhook { callback: callback, secret: secret }
    await eventsub.subscribe(c, &sub, dest)
}
```

The returned ID, status and optional cost are owned. A webhook is pending
until Twitch verifies the callback. Keep the secret out of logs, including
the JSON returned by `encode`. To cancel, call
`(await eventsub.unsubscribe(c, &created.id))?`.

`(await eventsub.list(c, &mut bytes, &mut nodes))?` returns a JSON page
borrowing both buffers. Inspect `page.get("data")` and copy
`page.path("pagination.cursor")` before reusing them. Supply the cursor as
the fourth argument to get another page. Stop when the cursor is absent.

## Custom WebSocket loop

1. Call `session()` per socket. Use a separate deadline while awaiting
   welcome. For each complete text frame, call `parse(raw, &mut nodes)?`
   and `observe(&mut state, &envelope, now_ms)?` with monotonic milliseconds.
   The envelope borrows the frame and JSON tape. Its decoded reconnect URL
   owns up to 4096 bytes.
2. On welcome, create a subscription before `state.deadline_ms`. Call
   `subscribed(&mut state)` when the first one succeeds. Only notifications
   and EventSub keepalives renew the active deadline. Answer WebSocket
   Pings with Pong and send all API calls over HTTPS.
3. Keep one `dedup()` across sockets. For notifications and revocations,
   skip delivery when `duplicate(&mut ids, envelope.id)` returns true. The
   latest 256 distinct envelope IDs, each up to 128 bytes, are retained.
   Applications that need longer protection should persist IDs separately.
   Read the revoked subscription and reason from `subscription_id` and
   `status`.
4. During a requested handoff, keep reading the old socket for up to
   30 seconds. Verify the replacement host against your endpoint policy
   and preserve the request target. After the new welcome, mark the new
   session subscribed and close the old one. On unplanned connection loss
   or timeout, start a fresh session and renew all subscriptions. Twitch
   cannot replay missed notifications. [WebSocket lifecycle](https://dev.twitch.tv/docs/eventsub/handling-websocket-events/)

For active sockets, `live` uses `session(jitter_ms = 2000)` to allow for
keepalives that arrive just after the advertised idle interval. The
default `session()` has no allowance. The initial subscription and
handoff deadlines are unaffected.

[Offline examples](tests/eventsub.gyr) cover request encoding, pagination,
deletion, deadlines, duplicate delivery, migration and invalid input.
