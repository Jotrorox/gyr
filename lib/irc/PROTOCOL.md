# Requests and IRCv3 events

## Match concurrent requests

Use one `irc.requests` tracker per connection. Request `batch labeled-response` in the connection configuration. Set `required = "batch labeled-response"` if the application needs the server to support both. A [labeled response](https://ircv3.net/specs/extensions/labeled-response) can be a single line, an acknowledgement or a whole batch. Keep reading unrelated chat and session events during a request.

```gyr
use irc
use irc.requests

// With a registered session view s and a running queue q.
var pending = requests.pending<8, 16>()
var info = requests.whois("amy")?
let id = pending.enqueue(&s, &mut q, now_ms + 15_000, "WHOIS", &["amy"])?

// For every incoming line in order, including BATCH boundaries.
if let Some(r) = pending.respond(&ev.raw(), now_ms) {
    if r.id == id && r.status != requests.Status.TimedOut {
        if let irc.Event.Numeric(n) = ev { _ = info.apply(&s, &n)? }
    }
}
```

The two capacities bound simultaneous requests and open labeled batches, including nested ones. Set deadlines with an absolute monotonic millisecond clock and allow for queue delays. A hosted client without a runner can use `await c.request(&mut pending, deadline_ms, "WHOIS", &["amy"])`. Both send paths cancel the reservation if the write or enqueue fails. For custom transports use `pending.start(deadline_ms)`, send `ticket.tags` with `send_tagged` and call `pending.cancel(ticket.id)` on failure.

- `Pending` delivers each row and intermediate batch boundary. `Complete` marks a direct reply or the closing boundary. A labeled `ACK` confirms server processing only. Check the command's own completion criteria as well.
- `Failed` reports a `FAIL`, 400–599 numeric or monitor-list overflow. In a batch, inspect the individual error line when it arrives. The tracker remembers the failure until the outer batch closes.
- `Incomplete` releases a request whose batch boundary was malformed or exceeded the route table's capacity. Discard its partial results.
- `TimedOut` can arrive from `respond` or `expire`. Use `pending.next_deadline()` to schedule a wakeup even when the network is quiet. On wakeup, drain `pending.expire(now_ms)` until it returns `None`. A timeout frees the local slot. It does not recall a queued command. Late replies cannot match a new request.
- Recreate the tracker on reconnect. An untagged server response cannot be correlated reliably. Handle it as an ordinary event and let the deadline expire.

For custom labels, `requests.labels<16>()` provides just the batch routing. Pass every raw message to `observe(&msg)`. The returned label borrows the table or input until reuse and retains IRC escaping. Check `incomplete` for exceeded capacity or malformed batch boundaries.

## Read structured results

These helpers work with ordinary `Event.Numeric` messages even on servers without labels. Serialize ambiguous queries on those servers.

| Operation | How to consume the result |
| --- | --- |
| `await c.whois(nick)` | Build `requests.whois(nick)?` and call `info.apply(&s, &numeric)?` for each matching line. The accumulator owns its data and uses the server's nickname comparison. Check `complete` and `error`. Numeric 318 ends a successful reply. Repeated 319 rows append up to 2,048 bytes of channels. Exceeding storage returns `Error.Limit`. |
| `await c.whox(mask, "007")` | Check `s.supports_whox()` after ISUPPORT arrives. For 354 use `numeric.whox_entry()`, check the token and consume the borrowed channel, user, host, nick, flags, account and real name. Numeric 315 ends the query. Use `commands.whox_fields(&mut buf, token)` for a labeled WHO command with the same [WHOX](https://ircv3.net/specs/extensions/whox) field layout. |
| `await c.list()` | For 322 use `numeric.list_entry()` to get the channel, user count and topic. Numeric 323 ends the list. An optional filter parameter is passed to the server. Streaming allows arbitrarily many rows without retaining them. |

## Presence and identity

- Check `s.supports_monitor()` and `s.monitor_limit()` after ISUPPORT. Use `await c.monitor(commands.MonitorAction.Add, "amy,bob")` to subscribe. `Remove` takes the same argument. `Clear`, `List` and `Status` take no targets. [MONITOR](https://ircv3.net/specs/extensions/monitor) numerics 730–734 become `Event.Monitor` with a kind, comma-separated targets and an optional limit. Online names may include the user and host.
- `Event.Host` carries a CHGHOST username and host. `Event.SetName` carries a SETNAME real name. The roster updates existing users and reads real names from extended JOIN. Use `await c.setname("New Name")` after negotiating `setname`.
- After negotiating `draft/read-marker`, call `await c.markread(target)` to query a [read marker](https://ircv3.net/specs/extensions/read-marker) or pass a second argument such as `"2026-03-26T14:15:16.000Z"` to set it. `Event.MarkRead` supplies the target and bare timestamp, or `"*"` if unknown.

## Replies, reactions and typing

Negotiate `message-tags`. Chat replies retain their original event type, so a normal message handler still receives them. `ev.reply()` returns the referenced ID and chat message. `Event.Reaction` carries an ID, emoji and removal flag. Incoming tags retain wire escaping. Use `wire.unescape` before passing them to `c.reply_to` or `c.react`. Queue clients can build tag strings with `commands.reply_tags`, `commands.reaction_tags` and `commands.typing_tags`.

Treat outgoing [typing notifications](https://ircv3.net/specs/client-tags/typing) as a privacy preference. Use `await c.typing(target, events.TypingState.Active)` while composing ordinary text. Throttle all states per target by `events.TYPING_INTERVAL_MS` and skip slash commands. On `Event.Typing`, use `events.typing_ttl_ms(t.state)` to expire stale indicators. Clear the indicator on a message from that sender or a Done event.
