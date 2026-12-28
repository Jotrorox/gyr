# Tracking outgoing IRC messages

Use `irc.runner` when an application needs to distinguish an accepted queue entry from a completed write or a server response. Keep each receipt in memory for as long as it matters. It owns a copy of the exact payload and target. Use an ordinary untracked send for credentials and other sensitive commands.

## Sending

Request `echo-message`, `labeled-response`, `batch` and `message-tags` alongside the application's other capabilities. The desktop client's `session.CHAT_CAPS` includes them. Servers may offer only a subset.

```gyr
var receipt = q.track(&view, "#gyr", "Hello")?
var notice = q.track(&view, "Pat", "Ready", notice = true)?
```

Here `q` is the queue shared with the driver and `view` is the application's registered session. On success each receipt has a monotonically increasing ticket unique to that queue across resets. On error no message or ticket was committed. Pass optional serialized client tags in `tags`, such as the output of `commands.reply_tags`. The library reserves `label` and uses `gyr-send-<ticket>` when the server supports labeled responses.

For untracked commands, `q.send_tagged(tags, command, params, trailing)` accepts the same tag representation as `wire.encode_tagged`. Outbound slots allow the full 512-byte IRC command and the separate 4,096-byte tag section. Callers must negotiate the needed capabilities and escape untrusted tag values.

## Consuming progress

1. Wait with `await q.wait_activity()`. It wakes on incoming IRC lines, tracked write starts, completed outgoing commands and disconnects. A single consumer calls `q.take_progress()` to clear the outbound progress flag, even if no input is waiting. The original `q.wait()` still waits for input or disconnect.
2. Call `receipt.refresh(&q)` for each outstanding receipt. The queue retains a write watermark and current write ticket. Polling remains accurate across multiple completions.
3. Drain inbound lines in wire order and update the application session. Pass each live message to `labels.observe(&msg)` with a per-connection `var labels = requests.labels<8>()`. Feed the resulting optional label to `receipt.observe(&view, &msg, label)` until the first match, in ticket order. Include both boundaries of labeled batches. Exclude history playback. Omit the fourth argument if no batch labels are needed.
4. After the driver stops, drain any buffered responses, then call `receipt.refresh(&q, disconnected = true)` before `q.reset()`. Reset the label tracker on every new connection. Discarding queue state before the final refresh loses evidence of which writes started.

| Status | Meaning |
| --- | --- |
| `Queued` | Waiting for the driver. |
| `Writing` | A transport write started. A final result is still pending. |
| `Written` | The stream accepted the full command. This is the strongest signal available without confirmations. |
| `Acknowledged` | The server sent an ACK with the matching label. |
| `Echoed` | The server echoed a matching message from this nickname and target. |
| `Rejected` | A matching labeled FAIL or error numeric arrived. |
| `Unsent` | The connection ended before this write began. |
| `Unknown` | A write was interrupted or a requested confirmation never arrived. |

Servers without labels can echo identical messages. Match those echoes in send order by command, nickname, target and exact wire body. Never attribute an unlabeled error to a particular message. An acknowledgement or echo cannot prove that the recipient saw the message.

## Desktop behavior

The desktop client keeps the latest 64 retry records per network in memory. It gives the server 60 seconds after a completed write to provide a negotiated confirmation. A timeout or interrupted write displays **Unknown**. **Retry** is an explicit action and can produce a duplicate when the outcome was unknown. The client preserves the original message body, formatting, action or notice type, and reply ID. It refuses to retry into a renamed conversation.

The transcript updates the original row in place. Local history records a successful server response, or a completed write when the server offers neither confirmation capability. Service commands, rejected sends and uncertain delivery attempts stay out of the archive. Reconnecting never automatically resends chat.
