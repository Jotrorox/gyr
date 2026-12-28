# Build an event-driven bot

Start with the [runnable example](../../examples/twitch_framework/README.md).
The builder owns its configuration, channels, commands, cooldowns and timers.
A normal Gyr struct owns your application state. Its synchronous `on_event`
method selects callbacks for the current delivery. Gyr specializes these
calls at compile time. No function or closure needs to outlive a dispatch.

The following test exercises the same command and handler used by `serve`.
It runs locally with synthetic IDs and never reads credentials.

```gyr
use std.str
use twitch
use twitch.app
use twitch.commands
use twitch.common.Error
use twitch.config
use twitch.events
use twitch.gateway
use twitch.mock

struct Counter { pings: u32 }

fn on_event(state: &mut Counter, ctx: &mut twitch.Context) -> Result<(), Error> {
    fn ping(c: &mut twitch.Context, _cmd: &commands.Command) -> Result<(), Error> {
        state.pings += 1
        c.reply("Pong!")
    }
    ctx.on_command(1, ping)
}

fn configure(b: &mut twitch.Bot) -> Result<(), Error> {
    b.join("demo")?
    b.command("ping", 1, cooldown_ms = 2000, strict = true)?
    b.alias(1, "p")?
    b.enable_help()
}

#[test]
fn offline_ping() {
    var b = app.new(config.parse("TWITCH_CHANNELS=demo").unwrap())
    configure(&mut b).unwrap()
    let plan = gateway.plan("2", &["42"]).unwrap()
    var sim = mock.simulator("2", "42")
    var state = Counter { pings: 0 }
    let m = mock.receive(&mut sim, "3", "!p").unwrap()
    b.dispatch(&plan, events.Event.Chat(m), 0, &mut state).unwrap()
    assert(state.pings == 1)
    assert(str.eq(&b.pop().unwrap().text, "Pong!"))
}

async fn connect() -> Result<(), Error> {
    var b = twitch.bot_from_env()?
    configure(&mut b)?
    var state = Counter { pings: 0 }
    await b.serve(&mut state)
}
```

## Select a sender and channels

`twitch.bot_from_env(path = ".env")` calls [config.load](config.md). No
network or native credential store is accessed until you call `serve`.
Set `TWITCH_CLIENT_ID` and `TWITCH_BOT_USERNAME`. Choose channels explicitly.

- `b.join("demo")` accepts a bare login or a leading `#`. Repeated joins
  are harmless. If `TWITCH_CHANNELS` is set, every join must be on that list.
- `b.join_configured()` selects the whole configured list. It rejects an
  empty list. No implicit channels or wildcards are supported.
- Live startup checks the selected accounts and resolves numeric IDs.
  Incoming events and outgoing actions are checked against those IDs.
  `b.dispatch` takes an explicit numeric plan for offline tests.
- Relayed chat and notifications from other rooms are ignored. Messages
  from the bot are ignored by default. Setting `b.allow_self = true`
  allows the broadcaster to issue commands as the bot. Avoid replying to
  your own replies in a raw chat handler.

## Commands and event callbacks

`b.command(name, id, permission, cooldown_ms, global_ms, description, guard,
strict)` registers a command without its prefix. Options after the ID have
defaults. The ID is any `u32` except `0xFFFF_FFFF`, which is reserved for
help. Register a subcommand with spaces, such as `"music add"`.
`b.argument` and `b.alias` use the same IDs. See [the command guide](commands.md)
for typed arguments, permissions, time windows and middleware.

`b.enable_help()` registers a built-in help command. It lists commands
available to the caller, including custom guard checks. A named lookup
such as `!help music add` displays the usage and aliases. The built-in
handler consumes the command and silently ignores inaccessible names.

Every other accepted event reaches `on_event`. Ordinary chat also reaches
this method. Only admitted commands have `ctx.command`. A command denied
by permissions, cooldowns or argument validation has `ctx.issue`. Use
`ctx.on_command(id, callback)` to run a command and `ctx.on_chat(callback)`
for general chat. Avoid interpreting unauthorized commands a second time.

A callback takes `&mut twitch.Context` and a reference to the typed event
or command, then returns `Result<(), twitch.Error>`. Use `b.watch(app.Topic.Raid)?`
to request incoming raids, for example. Topics apply to every selected room.
Request only the [permissions needed by each subscription](https://dev.twitch.tv/docs/eventsub/eventsub-subscription-types/).

| Topic | Context method | Payload |
| --- | --- | --- |
| Chat, always included | `on_chat` | `chat.Message` |
| `Follow` | `on_follow` | `events.Follow` |
| `Raid` | `on_raid` | `events.Raid` |
| `Subscribe` | `on_subscribe` | `events.Subscription` |
| `Resubscribe` | `on_resubscribe` | `events.Resubscription` |
| `Gift` | `on_gift` | `events.GiftSubscription` |
| `Cheer` | `on_cheer` | `events.Cheer` |
| `Redemption` | `on_redemption` | `events.Redemption` |
| `StreamOnline` | `on_stream_online` | `events.StreamOnline` |
| `StreamOffline` | `on_stream_offline` | `events.StreamOffline` |
| `ChatNotification` | `on_chat_notification` | `events.ChatNotification` |

`ctx.reply(text)` threads a reply to the current chat message.
`ctx.say(text)` posts to the current channel. `ctx.schedule(delay_ms, text,
every_ms = 0)` returns a job ID for `ctx.cancel(id)`. The [scheduler](scheduler.md)
also runs while chat is idle. Jobs live in memory. Event fields and parsed
arguments are borrowed for this callback. Copy data needed by asynchronous
workers. [Sachiko](../../examples/sachiko/README.md) shows this pattern
for Helix requests, video detection and a SQLite worker.

For custom guards, pass a mutable policy to `b.serve_with(&mut state, &mut policy)`
or `b.dispatch_with(&plan, ev, now_ms, &mut state, &mut policy)`. Implement
`guard(&mut self, id: u32, message: &chat.Message) -> bool` and
`before(&mut self, message: &chat.Message, cmd: &commands.Command) -> bool`.
The default policy denies nonzero guards. The [framework tests](tests/framework.gyr)
show how these hooks affect help and dispatch.

## Run and stop

- `b.serve(&mut state)` uses a user token for a direct WebSocket. Sign in
  with [twitch_login](../../examples/twitch_login/README.md). A 401 on a
  managed credential triggers a refresh, an identity check and a native
  save before reconnecting. Repeated immediate failures stop the bot.
  An explicit `TWITCH_TOKEN` overrides the native store for this run and
  is never rotated automatically. Read-only credentials cannot send.
- User tokens can relay chat to other participants in a Shared Chat
  session. The runner checks for a session before each write and refuses
  to send if one is active or the check fails. Session state can change
  between the check and the write. Use hosted mode when source-only
  delivery must be enforced by Twitch.
- `b.serve(&mut state, app.Mode.Hosted("bot.conduit.json"))` uses an app
  token, `TWITCH_CLIENT_SECRET` and the configured sender's grants. It
  takes an exclusive state lock, resumes or creates a [dedicated conduit](gateway.md),
  reconciles subscriptions on fresh connections and sends with
  `for_source_only=true`. Keep the state file across restarts. To retire
  that deployment explicitly, call `await b.cleanup("bot.conduit.json")`.
- `ctx.stop()` or the appearance of an optional `stop_file` passed to
  `serve` stops intake and drains already queued replies. Future jobs
  are not delivered during shutdown. Remove the marker before restarting.
  A connection gap discards waiting writes. Failed HTTP writes are never
  retried. A declined chat message is counted and the writer continues.
- The eight-action queue is paced at one send per 1.5 seconds per runner.
  Coordinate limits when sharing one sender. A full outbound queue
  reports a drop. An overflowing inbound queue ends the run with
  `Error.QueueFull` because important events may have been lost.
- Set `b.logging = true` for JSON lifecycle and delivery records.
  `app.snapshot(&b.stats, &mut out)` returns the JSON byte count for a
  metrics collector. Counters exclude usernames, message text and tokens.
  [Channel analytics](analytics.md) are tracked separately.
