# Resuming a conversation

The [IRCv3 CHATHISTORY extension](https://ircv3.net/specs/extensions/chathistory) lets clients retrieve missed messages when the server keeps history. Request `draft/chathistory server-time batch message-tags` in the session capability list. The server controls which targets and dates are available. When history is unavailable, the desktop client continues with live chat and any saved local lines.

## Integrating a runner

Import `irc.history` and keep one `history.Cursor` per target. Start with `var cursor = history.EMPTY`. An optional saved checkpoint can be restored by copying a UTC server timestamp into `cursor.time` after checking `history.valid_time`. Keep cursors independent for each network and account.

Call `cursor.schedule()` after the client's own JOIN or after restoring an open private conversation. Run `cursor.pump(&protocol, &mut queues, target, 48)?` after registration and after processing incoming data. It queues a request only when needed and returns whether it did so. On `QueueFull`, wait for writable capacity and retry. A new conversation uses LATEST. A conversation with a checkpoint uses AFTER and can fetch additional pages. Each response advances the checkpoint independently of interleaved live traffic. An end marker, an empty page or a page without forward progress completes catch-up. The 32-page safety limit returns `Error.Limit`. Schedule again to continue from there.

Create one `history.tracker<32>()` per connection. Call `tracker.observe(&event)?` for **every** event before passing it on to other handlers. The resulting item borrows the tracker and event until their next use.

- For `Kind.Live`, process live events normally. Feed server-time to the relevant cursor using `cursor.live(item.time)`.
- For `Kind.Start`, `Kind.Message` and `Kind.End`, select the cursor matching `item.target` under the session's casemapping. Call `cursor.playback(&item)?` even for messages already displayed. Render only messages from a conversation you expect. Suppress notification and bot side effects for replay.
- Ignore `Kind.Skip`. It includes historical state changes, which cannot describe current channel membership.

Use `history.recent<256>()` and `recent.duplicate(decoded_id)` on both live traffic and replay to skip previously displayed message IDs. IDs are case sensitive. Decode wire tags with `wire.unescape` first. The ring stores IDs up to 128 bytes and evicts old values in insertion order. Missing and oversized IDs always pass through. The desktop client also compares with the current transcript, including saved messages. A network without usable IDs can show duplicate lines. Timestamp-only checkpoints can miss distinct messages sent in the same millisecond across a page boundary.

A fresh connection needs a fresh tracker and a fresh schedule for each restored conversation. Keep checkpoints and the recent ID cache as long as they refer to the same network and identity. The [desktop example](../../examples/irc_chat/src/timeline.gyr) demonstrates how to route replies and avoid alerts during recovery.

## Local history

The desktop client stores 128 lines per open tab and displays 48 at a time. **Older** and **Newer** move between pages, including pages of a search. Live messages continue arriving while reading older pages. **Jump to latest** resumes following the conversation.

**Save local history** is opt-in. The client stores plaintext in `~/.gyr-irc/`, with a maximum of 128 conversation logs. Each log defaults to 1 MiB. The history controls or `/retention` cycle among 128, 512, 1024 and 4096 KiB per conversation for the network. The next write to each oversized file discards its oldest complete records. Existing logs without message IDs still load.

**Export** or `/export` writes the active conversation's retained records to a new private text file in the same directory. The status line shows the filename. **Clear history** or `/clearhistory` requires confirmation and clears the active conversation's in-memory lines and its enabled local log. It leaves other conversations, separate exports, server-side history and the catch-up checkpoint alone. Network status and service conversations ending in `Serv` are never saved or exported.
