# Commands, permissions and help

Use `twitch.commands` to route chat to application-defined IDs. The router
shares its outgoing queue with [the bot module](bot.md). This test handles
a moderator's `!q` alias and generates help from the same registration.

```gyr
use std.str
use twitch.bot
use twitch.commands
use twitch.commands.Kind
use twitch.mock

#[test]
fn music_queue() {
    var sim = mock.simulator("robot")
    var r = commands.new("robot")
    commands.command(&mut r, "music add", 1, bot.Permission.Moderator,
        cooldown_ms = 3000, global_ms = 500, description = "Queue a song").unwrap()
    commands.alias(&mut r, 1, "q").unwrap()
    commands.argument(&mut r, 1, "position", Kind.Range { min: 1, max: 10 }).unwrap()
    commands.argument(&mut r, 1, "title", Kind.Rest).unwrap()

    let msg = mock.receive(&mut sim, "amy", "!q 2 Song of Storms", bot.Permission.Moderator).unwrap()
    let cmd = commands.dispatch(&mut r, &msg, sim.now_ms).unwrap().unwrap()
    assert(cmd.id == 1 && commands.integer(&cmd, 0).unwrap() == 2)
    assert(str.eq(commands.text(&cmd, 1).unwrap(), "Song of Storms"))
    bot.reply(&mut r.bot, &msg, "Queued!").unwrap()

    var out: [u8; 256] = [0; 256]
    let n = commands.help_for(&r, &msg, "q", &mut out).unwrap()
    assert(str.eq(&out[0..n], "!music add <position 1..10> <title...> (also !q) — Queue a song"))
}
```

## Register paths and arguments

`commands.new(self_id, prefix = "!")` borrows the user ID and prefix. Update
them with `bot.set_self(&mut r.bot, id)` and `commands.set_prefix(&mut r, prefix)`.
Keep both slices alive. The router copies the names, descriptions and schemas.

Register up to 64 commands with unique IDs and up to 64 aliases. Use a single
space between words when registering a path, with no prefix. Paths take up to
64 UTF-8 bytes and descriptions take up to 192. The router ignores ASCII case
in names and accepts whitespace between words. `commands.set_trim(&mut r, true)`
also accepts whitespace before and after the prefix.

The longest matching path wins. Register `music` and `music add` separately to
give them different permissions. Denying `music add` never calls the `music`
handler. An alias identifies exactly one command and shares its permissions,
arguments and cooldowns.

`cmd.args` borrows the trimmed argument string. With no schema, any arguments
are accepted unless `strict = true`. Adding a parameter enables validation.
Names take up to 32 bytes. Up to eight positional parameters are allowed.
Optional parameters follow all required ones. A `Rest` must be last.

| Kind | Accepted input | Getter |
| --- | --- | --- |
| `Word` | One nonblank token | `text` |
| `Rest` | Remaining text including internal whitespace | `text` |
| `User` | Optional `@`, then 1–25 ASCII letters, digits or underscores | `text` without `@` |
| `Bool` | `on`, `off`, `true`, `false`, ignoring ASCII case | `boolean` |
| `Integer` | Signed decimal in the `i64` range | `integer` |
| `Range { min, max }` | Signed decimal within inclusive bounds | `integer` |

Getters use zero-based indices and return `None` for a missing or mismatched
value. All text views borrow the message. Copy them before reusing its buffer.

## Dispatch and middleware

Pass monotonic milliseconds to `commands.dispatch` or `commands.handle`.
Both ignore ordinary chat, unknown names and messages from the bot. Both
check the built-in role first. Set a nonzero `guard` number at registration
to require an additional application check, even for the broadcaster.
Without a matching callback the router denies access.

`commands.handle(&mut r, &msg, now_ms, run)` calls a synchronous handler. The
optional named hooks can be local functions capturing application state.

| Hook | Signature | When it runs |
| --- | --- | --- |
| `guard` | `fn(u32, &chat.Message) -> bool` | Checks a nonzero guard after the role check. |
| `before` | `fn(&chat.Message, &commands.Command) -> bool` | Filters a validated command after the global cooldown check and before recording a user cooldown. |
| `run` | `fn(&mut bot.Bot, &chat.Message, commands.Command) -> Result<(), Error>` | Handles an admitted command. |
| `after` | Same as `run` | Runs after a successful handler. |
| `on_error` | `fn(&mut bot.Bot, &chat.Message, commands.Issue) -> Result<(), Error>` | Handles a refusal, invalid input or an error from `run` or `after`. |

`dispatch` also accepts `guard` and `before` and returns the admitted command
for a manual `match`. Choose one entry point per message. After a refusal,
inspect `commands.issue(&r)` for the ID, reason, optional argument index or
remaining milliseconds. The next dispatch clears it. By default, `handle`
returns `Ok(false)` for refusals and propagates handler errors. If `on_error`
recovers, it returns `Ok(false)`. Queued sends and cooldowns remain in place.
Storage exhaustion returns `Error.Limit` directly.

`cooldown_ms` applies per command, author and channel. `global_ms` applies to
that command across the router. Zero disables either duration. For a shared
limit across multiple commands, make a `commands.sliding(limit, window_ms)`
and call `commands.take(&mut window, channel_id, author_id, now_ms)` with
nondecreasing times. Each user in each channel has their own count. The window
holds up to 512 accepted calls in total and returns `Error.Limit` when full.
A zero limit or duration disables this check.

## Show help in chat

Register `help` with no arguments schema. Pass `cmd.args` directly to
`commands.help_for(&r, &msg, cmd.args, &mut out)`. An empty query lists
the available commands. Supplying a name or alias shows usage. Pass the same
`guard` as dispatch. Hidden and unknown paths return `Error.NotFound`.

`commands.list` returns the compact list alone. For internal tools,
`commands.find(&r, name)` returns a command ID and `commands.help(&r, id, &mut out)`
formats its usage without permission checks. Each formatter returns the byte
count or `Error.Limit` for a short buffer. Split long responses before sending
them through chat. The [command tests](tests/commands.gyr) cover the hooks,
permission checks, help output and cooldown boundaries.
