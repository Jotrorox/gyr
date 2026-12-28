# IRC bots and applications in Gyr

`irc` is a Tier 3 client library written in Gyr. A bot can await one event at a time. An interactive client can run the connection alongside its UI and exchange owned messages through bounded queues. The parser, session state machine and channel roster also work independently.

## Feature guides

| Building | Guide |
| --- | --- |
| A command-driven bot | [Routes, account permissions, middleware, timers, storage, metrics and a mock server](BOTS.md) |
| A hosted client | [Asynchronous name lookup, TLS, SASL and soju bouncers](CONNECTION.md) |
| A protocol-aware application | [Labeled requests, timeouts, WHOIS, WHOX, LIST, presence and IRCv3 events](PROTOCOL.md) |
| A reliable outbox | [Tracking writes, server confirmations and explicit retries](DELIVERY.md) |
| A conversation timeline | [Automatic catch-up, deduplication and paging](HISTORY.md) |

## Try it

From the repository root, use a server and channel where you have permission to run a bot. Choose an available nickname. The shell quotes keep the channel name intact.

```sh
build/gyr run examples/irc_bot -- --headless
build/gyr run examples/irc_bot -- irc.libera.chat mybot '#my-channel'
build/gyr run examples/irc_notify -- irc.libera.chat mynotifier '#my-channel' 'Build passed'
build/gyr run examples/irc_chat
```

- The [bot](../../examples/irc_bot/src/main.gyr) answers `!ping`, `!echo` and `!help`. It also accepts `mybot: ping` and direct messages. Set both `IRC_ACCOUNT` and `IRC_SECRET` to require SASL PLAIN. A per-user cooldown survives reconnects. The optional administrator-only `!stats` command, persistent counters and JSON logs are described in the [bot guide](BOTS.md). The headless bot runs a complete offline session.
- The [notifier](../../examples/irc_notify/src/main.gyr) waits for its own JOIN, sends up to 1024 bytes of text and checks for server errors through a PING round trip. A PONG alone cannot guarantee recipient delivery.
- The [desktop example](../../examples/irc_chat/README.md) opens a server and nickname form. It supports multiple saved networks, OS keychain sign-in, server history catch-up, message status, moderation, notifications, replies and opt-in searchable archives. Pass `--headless` to test it offline.

## Write a bot

Add the following to a hosted project's `gyr.toml`. When working directly in this repository, the examples use a relative path dependency instead.

```toml
[deps]
irc = { lib = "irc" }

[std]
features = { net = ["tls"] }

[build]
mono_budget = 120000
```

The following program keeps the connection owner in `main`, so a failed read or write always leads to a close.

```gyr
use fmt
use irc
use irc.bot

async fn listen(c: &mut irc.Client) -> Result<(), irc.Error> {
    (await c.join("#my-channel"))?
    var buf: [u8; irc.LINE_MAX] = [0; irc.LINE_MAX]
    loop {
        let ev = (await c.next(&mut buf, idle = 300.s()))?
        if let irc.Event.Message(m) = ev {
            if let Some(cmd) = bot.command(&m, "!") {
                if cmd.is("ping") { (await c.reply(&m, "pong!"))? }
            }
        }
    }
}

async fn main() {
    let cfg = irc.config("irc.libera.chat", "mybot")
    var c = match await irc.connect(&cfg) {
        Ok(client) => client,
        Err(e) => {
            fmt.eprint("Connection failed: {}\n", e)
            return
        }
    }
    let result = await listen(&mut c)
    c.close()
    if let Err(e) = result { fmt.eprint("Disconnected: {}\n", e) }
}
```

`connect` returns after the network's welcome (001). The server may assign a different nickname. Read it with `c.state.protocol.nick()`. `next` answers PING automatically and returns the next application event. Each completed line, including PING, resets the optional idle deadline. The default has no idle deadline. Keep calling `next` while the connection is in use, or use the runner for long-running work.

**Event text borrows the receive buffer until reuse.** Copy anything you keep across reads. Match `irc.Event` variants such as `Message`, `Notice`, `Action`, `Join`, `Nick`, `Mode`, `Topic`, `Names`, `Batch` and `Numeric`. Unknown messages arrive as `Raw`. Every event supports `ev.raw()`. The original command, source, tags and parameters remain available. A successful JOIN write only means the request was sent. Check `Join(j)` with `j.own` or look for a refusal numeric.

## Connections and identities

- `irc.config(host, nick)` defaults to verified TLS on port 6697, a 30-second connection and registration deadline, and the system roots. The first successful system root load is cached in a 512 KiB buffer. For a private trust store pass `anchors` as concatenated DER certificates. An explicit `address` bypasses DNS while retaining the host for SNI and verification. DNS runs on bounded resolver workers and shares the connection deadline. See [Gyr TLS and its limits](../../docs/networking.md#verifying-a-tls-server).
- `user` and `realname` control USER. `password` is the optional server PASS. Set `account` and `secret` together for [SASL PLAIN](https://ircv3.net/specs/extensions/sasl-3.1), or provide `identity = Some(id), external = true` for client-certificate authentication. For SCRAM-SHA-256 or OAUTHBEARER, select `sasl` explicitly. The [connection guide](CONNECTION.md) covers credentials and bouncer network selection. Required authentication fails closed. Keep config slices alive for the entire connect or reconnect operation.
- `capabilities` and `required` are space-separated [IRCv3 capability](https://ircv3.net/specs/extensions/capability-negotiation) names. Setting `capabilities` replaces the optional list. The default requests message tags, server time, account tags, extended join, multi-prefix, account, away, host and real name updates, batches and read markers. Use `session.CHAT_CAPS` to also request echoes, labeled responses and server history. `required` adds mandatory names. Query `c.state.protocol.has("account-tag")` at time of use because capabilities can change. A session stores up to 64 requested names in 500 bytes.
- For privileged commands use `bot.authorized(&c.state.protocol, &m, "account")` on a verified connection. It checks the current message's server-provided account tag exactly and rejects missing identity. A roster entry may be stale. Use `bot.cooldowns<64>(1000)` with monotonic milliseconds for throttling. Command matching excludes echoes, notices, CTCP and batch playback. `cmd.argument(i)` returns a zero-based, optionally quoted argument. `cmd.args` keeps the free-form tail.
- `c.quit(reason)` sends QUIT. On successful termination call `await c.stream.shutdown()`, then `c.close()`. A transport error or cancelled I/O requires closing and discarding the connection. For automatic recovery use [irc.reconnect](src/reconnect/reconnect.gyr). Its handler runs after each fresh registration and configured JOIN requests. The default policy retries up to six times with exponential backoff and jitter, from 500 ms up to 30 seconds. Only closed connections, transport errors and timeouts retry. Sent chat is never replayed.

## Messages and extensions

Use `say`, `notice`, `action`, `reply`, `nick`, `join`, `part`, `topic`, `kick`, `mode`, `whois`, `away`, `ctcp` and `ctcp_reply` on the hosted client. `reply` picks the sender for a direct message and the original target for a channel message. `say_split` explicitly allows multiple commands, splitting valid UTF-8 at code point boundaries. Ordinary sends reject overlong lines. `irc.format` provides style toggles, decimal and RGB colors, and `strip`. Escape terminal control characters separately when displaying untrusted text.

`c.send(command, params, trailing)` and `c.send_tagged(tags, command, params, trailing)` take individual parameters and an optional final parameter, e.g. `Some("two words")`. The encoder adds the colon and CRLF, and rejects embedded NUL or line breaks. Tags are serialized without the leading @ or trailing space. Call `wire.escape` for tag values and `wire.unescape` to read escaped fields, including `msg.tag(key)`. The ordinary IRC limit is 512 bytes including CRLF. [Message tags](https://ircv3.net/specs/extensions/message-tags) have separate limits of 8191 incoming and 4096 outgoing bytes, including delimiters.

| Optional operation | Capabilities to request | Application use |
| --- | --- | --- |
| `reply_to`, `react` | `message-tags` | Pass the decoded message ID. Reactions use draft tags. |
| `labeled` | `labeled-response batch` | Match a reply using `ev.label()` or the enclosing batch label. |
| `history` | `draft/chathistory batch server-time` | Request the latest messages for a target. |
| `multiline` | `draft/multiline batch` | Supply a unique batch ID and one slice per line. The hosted client checks the [negotiated limits](https://ircv3.net/specs/extensions/multiline). |

For nested batches, create `var batches = events.batches<4, 8192>()` and feed every event to `batches.collect(&ev)?` in order. A delivery of kind `Pending` needs no action. For `Event` use the original event. For `Multiline` use the assembled text, target, source and notice flag before the next collection. `history` distinguishes historical messages from live traffic. Recreate the collector on error or reconnect. Historical membership and nickname playback via `draft/event-playback` is unsupported.

## Interactive clients

The [chat example](../../examples/irc_chat/src/main.gyr) shares one cooperative executor between GUI and network tasks.

1. Copy the registered protocol with `var view = c.state.protocol`. Allocate `var q = runner.queues<16, 8>()` for 16 incoming lines and eight outgoing commands.
2. Run `runner.run(&mut c.stream, &mut c.state, &mut q, interval = 90.s())` alongside the application. The driver owns I/O. It spaces outgoing commands by 500 ms by default and gives protocol replies priority. An optional heartbeat sends PING after a quiet interval and times out after a second quiet interval.
3. Consume `await q.next_event(&mut view, &mut buf)`. A GUI can wait on `q.wait()`, then drain `q.try_next(&mut buf)` and call `runner.decode(&mut view, msg)`. Decode every line in order. The driver's protocol may already reflect a later nick change.
4. Use `q.say` and `q.send` to enqueue owned commands. On `QueueFull`, wait on `q.wait_writable()` and retry. A full input queue pauses reads until the application drains it. `q.quit(reason)` reserves a slot and drains ordered output before QUIT. Close the stream when the driver ends. Allocate fresh queues on reconnect or use `q.reset()` once the driver and queue users have stopped. Reset discards all pending data.

For a tracked send, use `var receipt = q.track(&view, target, text)?`. Use `q.wait_activity()` to wake for either reads or write progress. See [delivery tracking](DELIVERY.md) for the polling order and when a manual retry may duplicate a message.

Use [a history cursor per conversation](HISTORY.md) to fetch missed messages while ordinary events continue to arrive. Route replay before any live roster or notification handling. Use [request trackers](PROTOCOL.md) to associate concurrent replies with their originating commands.

For a roster use `var network = state.new<256, 8, 512>()` and `network.apply(&view, &ev)?` for each live event. The capacities bound users, channels and memberships separately. Look up indices with `network.user`, `network.channel` and `network.membership`. Names follow the server's CASEMAPPING, CHANTYPES and PREFIX. The roster tracks mode flags and leaves mode lists and keys to applications. On `Limit` the roster may be incomplete. Reset it on reconnect.

## Other transports and tests

`irc.client` works with any connected `std.stream.Stream`. Keep one `client.new()` per stream. Register with `client.open(&mut stream, &mut c, &cfg, &mut buf)` using `session.config(nick)`. Use `client.start` followed by `client.step` to inspect registration events through `Ready`. Use `client.next` and `irc.commands` afterwards. Only set `verified = true` on a transport whose TLS peer you verified. The low-level command helpers leave capability checks to the caller.

For manual I/O, `wire.parse` borrows a line with or without CRLF. `wire.receive` handles fragmented reads with a persistent `wire.reader()`. Use `session.start`, `session.receive`, then `session.update` after the welcome. Pass a `session.TX_MAX` buffer and send exactly the returned number of bytes each time. Call `session.tick` once per optional heartbeat interval. Decode messages with `events.decode(&s, msg)` after applying protocol changes.

Run the offline unit tests, local TLS and queue tests, and GUI interaction checks from the repository root.

```sh
build/gyr test --locked lib/irc/tests
./test/run.sh irc test/irc
build/gyr run examples/irc_chat -- --headless
```
