# Chat commands and offline tests

Register commands by name and give each one an application-defined number.
The router checks the message, permissions and cooldown before returning the
number and its arguments. The handler can keep state in a local variable or
a struct. Here is a complete offline test.

```gyr
use std.str
use twitch.bot
use twitch.chat
use twitch.common.Error
use twitch.mock

#[test]
fn echo() {
    var sim = mock.simulator("robot")
    bot.command(&mut sim.bot, "echo", 1, cooldown_ms = 2000).unwrap()
    var replies: u32 = 0

    fn run(b: &mut bot.Bot, msg: &chat.Message, cmd: bot.Command) -> Result<(), Error> {
        if cmd.id == 1 && cmd.args.len() > 0 {
            bot.reply(b, msg, cmd.args)?
            replies += 1
        }
        Ok(())
    }

    let msg = mock.receive(&mut sim, "alice", "!echo hello").unwrap()
    assert(bot.handle(&mut sim.bot, &msg, sim.now_ms, run).unwrap())
    let out = bot.pop(&mut sim.bot).unwrap()
    assert(str.eq(&out.text, "hello") && replies == 1)
    assert(str.eq(&out.reply_id, msg.id))
    assert(mock.message(&mut sim, "alice", "!echo again").unwrap().is_none())
    mock.advance(&mut sim, 2000)
    assert(mock.message(&mut sim, "alice", "!echo again").unwrap().is_some())
}
```

## Connect a bot

The [bot example](../../examples/twitch_bot/src/main.gyr) passes a configured
`bot.Bot` to `twitch.run_bot`. In your `on_chat` function use
`bot.dispatch(b, msg, clock.monotonic_us() / 1000)?` with `use os.clock`.
Match the resulting `Some(cmd)` on `cmd.id`, or use `bot.handle` as above.
The latter returns `true` if it called the handler and propagates handler errors.
The callback runs synchronously. Keep it short and copy data needed for later work.

- `bot.new(self_id, prefix = "!")` borrows both slices. The runner sets the
  bot's user ID after validation. The router ignores the bot's own messages.
  Raw `on_chat` also receives self echoes, so check the sender explicitly if
  replying outside the router.
- Register up to 64 names of up to 64 UTF-8 bytes each, without the prefix.
  Matching starts at byte zero. The prefix is exact and the name ignores
  ASCII case. A duplicate registration is an error. Arguments borrow the
  message text with surrounding ASCII whitespace trimmed. Use `str.fields`
  to iterate over words.
- The optional `permission` argument defaults to `bot.Permission.Everyone`.
  `Moderator`, `Vip` and `Subscriber` each require the corresponding role in
  the receiving channel. A founder badge counts as a subscription. The
  broadcaster can run all commands, including `Broadcaster` commands.
- `cooldown_ms` defaults to zero. A nonzero cooldown starts on successful
  dispatch for each command name, channel ID and author ID. The router ignores
  a denied message without extending the cooldown. It returns `Error.Limit`
  when all 256 entries are active.
- `bot.say(b, channel_id, text)` and `bot.reply(b, msg, text)` copy each send
  into an eight-entry FIFO. Text must be nonblank UTF-8 of at most 500 Unicode
  scalars. Channel IDs fit 64 bytes and reply IDs fit 128. A full queue
  returns `Error.QueueFull`. The chat runner drains it automatically. If you
  drive the bot yourself, inspect `bot.pending(b)` and consume each
  `bot.pop(b)` once. Queuing a message does not confirm delivery.

## Simulate events

`mock.simulator(self_id, channel_id = "channel", prefix = "!")` starts at
zero milliseconds. `mock.receive` accepts optional `role` and `color`
arguments. It creates a chat message through the regular decoder. For a
broadcaster message use the channel ID as the author. `mock.message` combines
receive and dispatch for tests that only need the matching command. It
consumes the same cooldown as `bot.handle`, so use one path per input.

`mock.raid(&mut sim, "john", 85)`, `mock.follow(&mut sim, "alice")` and
`mock.redeem(&mut sim, "bob", "Spawn Dragon")` return typed notification
events. Supply your own event object to `mock.event(&mut sim, kind, body)`
to exercise other schemas. Use `live.replay` for full WebSocket envelopes.
Read the returned views before reusing the simulator or fixture bytes.

See the [tests](tests/bot.gyr) for queue overflow, role checks and event replay.
