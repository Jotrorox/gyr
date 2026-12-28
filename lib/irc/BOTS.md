# Building a bot

The [example bot](../../examples/irc_bot/src/main.gyr) registers commands, filters events, runs timers and drives IRC in the same cooperative executor. Start with its offline exchange. It uses [an in-memory IRC server](src/mock/mock.gyr) and never connects to a network.

```sh
build/gyr run --locked examples/irc_bot -- --headless
build/gyr test --locked lib/irc/tests
```

For a live connection, choose a server and channel where you can run a bot.

```sh
IRC_BOT_STATE="$HOME/gyr-bot.json" IRC_BOT_LOG=1 \
    build/gyr run --locked examples/irc_bot -- irc.libera.chat mybot '#my-channel'
```

Try `!ping`, `!echo hello`, `!help` or `!help echo`. In a direct message, omit the exclamation mark. In a channel, `mybot: ping` works too. Each sender gets one command per second.

| Environment variable | Purpose |
| --- | --- |
| `IRC_ACCOUNT` and `IRC_SECRET` | Set both to authenticate the bot itself over verified TLS using SASL PLAIN. |
| `IRC_BOT_ADMIN` | Set the exact IRC account permitted to use `!stats`. The reply goes privately to the requester. Without this setting, the command is inaccessible. |
| `IRC_BOT_STATE` | Optional path for the cumulative command count. The parent directory must exist. Changes are saved every 30 seconds and on disconnect. An abrupt exit can lose unflushed increments. |
| `IRC_BOT_LOG=1` | Write one JSON record per dispatch decision and a metrics snapshot every minute to standard error. Chat text, credentials, nicknames and account names are excluded. |

## Command and event handling

Use `irc.bot` with a table of rules and optional grants. Give commands unique positive IDs. Keep the table, grants and their strings alive for the lifetime of the router.

```gyr
let rules = [
    bot.rule(1, "ping", "Check if the bot is alive"),
    bot.rule(2, "echo", "Repeat the supplied text", "text"),
    bot.rule(3, "stats", "Send private statistics", groups = 1),
]
let grants = [bot.Grant { account: "operator", groups: 1 }]
let registry = bot.router("!", &rules, &grants).unwrap()
```

`groups` is a bit mask. A rule with zero is public. A restricted rule requires at least one group shared with the caller. Grants for the same account combine. Set up a separate router for each network. Grant access only on a verified connection. The router uses the decoded `account-tag` of the current message and compares it exactly. A matching nickname, missing account, revoked capability or client-only tag cannot confer privileges.

Implement [the three methods of `bot.Handler`](src/bot/router.gyr) in the module that defines your handler type. Gyr resolves these methods at compile time.

1. `on_event` sees every decoded event. Return false to consume it before command processing. Use this hook to update application state on joins, topic changes or server errors.
2. `before_command` applies middleware to addressed commands, including unknown names and help. Run cooldown and ignore checks here. Returning false stops dispatch. Avoid privileged actions at this stage because authorization is still pending.
3. `on_command` receives the ID of an authorized command, the original message, parsed arguments and a bounded output slice. Use `bot.respond(out, text)` or write the bytes yourself and return the count. Zero requests no reply. For work requiring a network or disk operation, record an owned action in the handler and process it after dispatch.

Call `registry.dispatch(&mut handler, &view, &ev, now_ms, &mut out, &mut counts)` once per event. Only live, addressed PRIVMSGs go through command processing. Echoes, notices, CTCP and batch playback are excluded. Fields in `ev`, the message and command borrow the read buffer. Copy anything needed after the next read.

Automatic help reserves ID zero and the name `help`. It filters the list and detailed descriptions by the caller's permissions. Unknown or restricted commands never invoke the command handler. The resulting `bot.Report` contains the status, ID, reply byte count and optional error. Send only `out[0..report.bytes]` and only when the count is positive. Delivery remains the caller's responsibility. Keep generated help and replies within the IRC wire limit, including the target and command.

Initialize `counts` with `bot.metrics()`. Every dispatch updates it, including filtered events and failures. Call `report.log_json(epoch_ms, &mut buf)` or `counts.metrics_json(&mut buf)` to serialize records for your own sink. Each returns a byte count and leaves adding a newline to the sink.

## Scheduling work

`bot.jobs<N>()` holds up to N independent IDs. Use one monotonic clock in milliseconds for scheduling and polling. Scheduling the same ID again replaces it. Zero is reserved.

```gyr
var jobs = bot.jobs<4>()
jobs.schedule(1, now_ms + 5000).unwrap()
jobs.schedule(2, now_ms + 60000, 60000).unwrap()
```

The first job runs once, the second every minute. Drain `jobs.pop_due(now_ms)` until it returns `None`. Late recurring jobs fire once and resume their original cadence. `jobs.cancel(id)` removes a job and `jobs.deadline()` returns the next wake time. In an async application keep `runner.run` alive while selecting between `q.wait()` and `timer.after(...)`, as in the example's `serve`. Cancelling a socket read for each timer could lose an incomplete IRC line.

## Saving state

`irc.bot.store` provides a small key/value snapshot for a single writer. `store.new()` creates an empty store. Use `state.set(key, value)`, `state.get(key)` and `state.remove(key)`. The store holds up to 32 UTF-8 entries with nonempty keys up to 128 bytes and values up to 512 bytes. A retrieved value borrows the store until its next mutation.

`state.load(path)` returns `Ok(false)` when the file is absent. Invalid JSON, duplicate keys, oversized input and read errors leave the current state intact. `state.save(path)` atomically replaces a plaintext JSON file using private file permissions. Keep credentials and other secrets out of this store. The operations are synchronous, so checkpoint infrequently or perform slow storage work off the executor.

## Testing with a mock server

`irc.mock.server<N>()` implements `std.stream.Stream`. N bounds unread server bytes and captured client bytes separately. Set `peer.chunk` to fragment reads. The default peer negotiates capabilities, learns the nickname, welcomes the client, acknowledges JOIN and PART and answers PING. Set `peer.capabilities` before registration to choose the advertised list. For precise error responses and custom registration scripts, set `peer.automatic = false` and queue your own server lines with `peer.send(...)`.

- `peer.output()` returns all client bytes since `peer.clear()`. Supply test credentials only.
- `await peer.expect("JOIN #gyr")` compares the next full line, omitting CRLF. On mismatch the cursor stays put. The test can inspect the complete capture.
- With no remaining input, the default read returns EOF. Use `peer.ends(mock.End.Reset)` to simulate a reset or `peer.ends(mock.End.Wait)` for a concurrent script that feeds new messages. Bound live scripts and expectations with a timeout.
- The mock simulates IRC at the stream boundary. It does not negotiate TLS or authenticate SASL. Use the repository's private loopback tests for the real transports.

See the [example exchange](../../examples/irc_bot/src/checks.gyr) for an interactive script and [the framework tests](tests/framework.gyr) for fragmented registration, grants, cooldown hooks, scheduling, persistence and failure cases.
