# Twitch for Gyr

Build a chat bot, overlay or Twitch application in pure Gyr. Local apps
receive [EventSub messages over WebSockets](https://dev.twitch.tv/docs/eventsub/handling-websocket-events/)
and send replies through [the Twitch API](https://dev.twitch.tv/docs/chat/).
Hosted apps can verify webhook deliveries and manage conduit shards. All
three paths share the same event types.

## Try it offline

Run the [framework example](../../examples/twitch_framework/README.md)
from the repository root. No Twitch account or network is needed.

```sh
build/gyr build --locked examples/twitch_framework -o build/twitch_framework
build/twitch_framework --demo
```

```text
Pong!
!ping, !help
Welcome, raiders!
```

The example handles an alias, enforces cooldowns and permissions, builds
help for the caller and greets a raid. The [bot guide](app.md) walks
through the builder, typed callbacks, live transports and shutdown.
Use [twitch_login](../../examples/twitch_login/README.md) to sign in and
verify the configured sender without posting a message.

| Example | What it demonstrates |
| --- | --- |
| [Framework](../../examples/twitch_framework/README.md) | Commands, aliases, delayed messages, raids, user and hosted modes |
| [Win counter](../../examples/twitch_bot/README.md) | A small chat handler, moderator-only increments and file persistence |
| [Overlay](../../examples/twitch_overlay/README.md) | A native chat window with inline emotes, moderation and alerts |
| [Sachiko](../../examples/sachiko/README.md) | Multiple channels, social commands, uptime, follow age, subscription notices, SQLite and optional [video analysis](../../examples/sachiko/DETECTOR.md) |

## Add the package

Merge these settings into a native application's `gyr.toml`. The examples
use a relative path to the checkout. The library dependency below uses
the Gyr package catalog.

```toml
[deps]
twitch = { lib = "twitch" }

[std]
features = { net = ["tls"] }

[memory]
tls = { connections = 4 }

[build]
mono_budget = 280000
```

The TLS slots allow for overlap during a WebSocket handoff, a Helix request
and token validation. Increase the count if you run more clients at once.
The package includes the Gyr SQLite dependency. Binaries that use the
[native credential store](config.md) also need its platform libraries.
On Linux these include libsecret and GLib.

## Use the low-level chat runner

Register a command once, then handle it in a synchronous `on_chat` function.
This example tests the same handler a live bot would use.

```gyr
use std.str
use twitch.bot
use twitch.chat
use twitch.common.Error
use twitch.mock

struct App { now_ms: u64 }

fn on_chat(app: &mut App, b: &mut bot.Bot, msg: &chat.Message) -> Result<(), Error> {
    if let Some(cmd) = bot.dispatch(b, msg, app.now_ms)? {
        if cmd.id == 1 { bot.reply(b, msg, "Pong!")? }
    }
    Ok(())
}

#[test]
fn ping() {
    var sim = mock.simulator("bot")
    var app = App { now_ms: sim.now_ms }
    bot.command(&mut sim.bot, "ping", 1).unwrap()
    let msg = mock.receive(&mut sim, "alice", "!ping").unwrap()
    on_chat(&mut app, &mut sim.bot, &msg).unwrap()
    let reply = bot.pop(&mut sim.bot).unwrap()
    assert(str.eq(&reply.text, "Pong!") && str.eq(&reply.reply_id, msg.id))
}
```

For live use, load the system roots with `tls.system_roots` and construct
`var c = twitch.client(client_id, token, anchors)`. All three slices are
borrowed. Use a raw user access token with `user:read:chat` and grant
`user:write:chat` for replies. Register commands on `var b = bot.new("")`
and call `await twitch.run_bot(&mut c, login, b, &mut app)`. Pass the
channel login without a leading `#`. Use a monotonic clock for cooldowns,
as in the [complete program](../../examples/twitch_bot/src/main.gyr).

- `twitch.run` starts with an empty command registry. A raw handler receives
  every chat message, including the bot's own echoes. `bot.dispatch` ignores
  those echoes and checks permissions and cooldowns.
- `twitch.run_managed` accepts a refreshable session and a `save_tokens`
  callback. It validates again after saving a rotated grant. A restart
  resets cooldowns and discards pending messages.
- One worker drains up to eight queued messages in order, waiting 1.5 seconds
  after each successful send. Coordinate [account limits](https://dev.twitch.tv/docs/chat/#rate-limits)
  across runners. Keep handlers short so the socket can keep reading.
- The runner returns errors for overflow, revocation and failed sends,
  including `Error.Dropped` if Twitch declines a message. It never blindly
  repeats a write. Use `helix.send_chat` directly for the detailed drop reason.

## Build an application

Use [Helix](helix.md) by itself to query streams, update a channel, moderate
chat or manage polls, predictions, rewards and clips. Use [the transport](transport.md)
for additional endpoints, connection reuse and scripted HTTP tests.

For a real-time application, run `live.listen` and a consumer on the same
executor. This example watches a numeric broadcaster ID with a user token.

```gyr
use std.fmt
use twitch.common.Error
use twitch.eventsub
use twitch.live
use twitch.transport

async fn consume(q: &mut live.Inbox) -> Result<(), Error> {
    var buf = live.buffer()
    loop {
        match (await live.next(q, &mut buf))? {
            live.Update.Notification(_) => fmt.println("Stream status changed"),
            live.Update.Gap | live.Update.Overflow(_) => fmt.println("Recheck stream status"),
            live.Update.Revoked { id, kind: _, status } => fmt.println("{} revoked ({})", id, status),
            _ => {}
        }
    }
}

async fn watch(c: &mut transport.Client, id: &[u8]) -> Result<(), Error> {
    let topics = [eventsub.stream_online(id), eventsub.stream_offline(id)]
    var q = live.inbox()
    select {
        r = live.listen(c, &topics, &mut q) => r,
        r = consume(&mut q) => r,
    }
}
```

Use `live.poll` to drain a queue from a render loop. The inbox owns eight
32 KiB frame slots. Each consumer needs a delivery buffer with space for
one frame and 2048 JSON nodes. Copy borrowed [event fields](events.md)
before the next delivery into that buffer. Use `live.replay` to inject
recorded notification or revocation envelopes in a test.

The listener validates the token at startup and every 3500 seconds. It
registers up to 300 [subscriptions](eventsub.md), reports `Connected` after
the first registration and continues reading while it adds the rest. A
planned move keeps the old socket active through the new welcome and emits
`Migrated`. A fresh connection after failure emits `Gap` and restores active
subscriptions. Revoked subscriptions stay disabled. The listener remembers
the last 256 distinct delivery IDs across reconnects. A full inbox reports
`Overflow(count)` after the backlog. Treat gaps and overflow as a reason to
refresh state from Helix. Twitch cannot replay missing events.

## Guides and tests

- [Bot builder and lifecycle](app.md), [configuration and native credentials](config.md), [OAuth and token rotation](auth.md)
- [Command schemas, aliases, guards and help](commands.md), [low-level routing and simulation](bot.md)
- [150 Helix operations](helix.md), [HTTPS and scripted clients](transport.md)
- [EventSub subscriptions](eventsub.md), [typed events and chat fragments](events.md)
- [Hosted gateway and recovery](gateway.md), [webhooks and conduits](hosted.md)
- [Timers](scheduler.md), [SQLite state](storage.md), [moderation](moderation.md), [analytics](analytics.md)
- [Emotes](emotes.md), [overlay components](overlay.md), [optional AI replies](ai.md)

Run `./test/run.sh twitch` for the [package tests](tests), [storage tests](storage_tests/tests),
a [local TLS WebSocket session](integration/src/main.gyr) and the examples.
These checks use ephemeral loopback sockets, bundled test certificates,
temporary files and synthetic responses. They require no Twitch credentials.
The detector integration check uses Python 3 when available.
