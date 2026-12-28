# Gyr IRC

Start the desktop chat client from the repository root.

```sh
build/gyr run --locked examples/irc_chat
```

Choose a nickname and optionally enter channels such as `#gyr, #help`. The default network is Libera.Chat over verified TLS on port 6697. Leave both SASL fields blank to connect as a guest. For SASL PLAIN, enter both an account and a password. Registration stops if the server certificate or authentication fails.

**Remember network, open chats and preferences** is checked for a new network. The OS keychain and plaintext local history are separate, opt-in choices. See [saved profiles and sign-in](PROFILES.md) for storage details and platform prerequisites. On Linux the keychain integration needs libsecret and GLib.

To start a temporary guest session, supply a server, nickname and optional channels. This leaves saved profiles alone.

```sh
build/gyr run --locked examples/irc_chat -- irc.libera.chat mynick '#my-channel'
```

## Getting around

- **+ Add** opens another network. Switch between up to eight connections in the sidebar. Each holds 23 conversations plus **Network**. Network shows server notices, WHOIS results and errors.
- **Channels** opens the channel browser. Enter a search phrase and select **Refresh** to filter a fresh list. Incoming invitations have **Join** and **Decline** buttons.
- Click the member count to show or hide the roster. Select a nickname to open a private chat or right-click it for moderation actions. The roster holds up to 2,048 users and 4,096 memberships. A limit warning means the list may be incomplete.
- Press **Tab** to complete a command or nickname and press it again to cycle through matches. **Up** and **Down** recall recent input and return to your draft. Each conversation keeps its own draft during the session.
- **Appearance** controls the palette, accent and message size. Formatted messages support IRC colors and text styles. Click an HTTP or HTTPS link to review the address before opening it. See [reading and appearance](STYLE.md).
- Outlines mark unread conversations. Counters track direct messages and highlights. **Mute** silences a conversation. **Notifications on** toggles alerts for a whole network. OS alerts omit names and chat text. On macOS, desktop notifications require an app bundle.
- **Edit** opens the profile. **Disconnect** leaves your chats open, and **Reconnect** starts a fresh session. **Remove network** frees a disconnected slot and removes any associated keychain entry. It leaves local logs intact.

## Sending and reading

Press **Return** or **Send**. The first status is **Queued**. **Written** means the connection accepted the full command. Some servers also send an acknowledgement or echo. These confirm server processing only. A matching server error marks a message **Rejected**. **Unsent** means a queued write never started. **Unknown** means a write was interrupted or a negotiated confirmation did not arrive within 60 seconds. Select **Retry** to resend explicitly. An uncertain message might arrive twice. The most recent 64 retry records per network stay in memory. See [delivery tracking](../../lib/irc/DELIVERY.md).

When the server supplies message IDs and message tags, right-click a message to reply or toggle a thumbs-up reaction. Hover over the timestamp to see its ID. Use `/react` for other emoji. Typing indicators from other users expire automatically. **Sharing your own typing activity is off by default.** Enable it per network with `/typing on`. Tags, reactions, read markers and typing depend on server and peer support.

Scroll up to hold the current view as messages arrive. **Older** and **Newer** move through 48-line pages. **Jump to latest** resumes following live messages. An unread divider marks where new messages began. On supporting servers the client synchronizes read markers when the conversation is visible at the bottom. Times use UTC.

**Search** or **Cmd/Ctrl+F** searches the current chat by sender or text. Enter a phrase and press **Return** or **Find**. Matching ignores case. **Done** or **Escape** returns to the live conversation.

## History and recovery

The client holds 128 lines per open tab in memory. With **Save local history** enabled, search and paging also read plaintext logs under `~/.gyr-irc/`. Each log defaults to 1 MiB. **History** lets you change the retention limit, export the active log as text, or clear the conversation after confirmation. Network status, service conversations ending in `Serv` and uncertain outgoing messages stay out of the archive.

After a transport loss or timeout, a worker retries up to six times with exponential backoff and jitter. A minute online restores the retry budget. It rejoins channels, rebuilds the roster and requests missed messages from servers supporting IRCv3 CHATHISTORY. No queued chat is automatically replayed. A deliberate disconnect, authentication failure, nickname conflict or certificate error stops retries. Closing the window gives queues up to 800 ms to drain and send QUIT.

[History and catch-up](../../lib/irc/HISTORY.md) explains the page limit, checkpoint behavior and deduplication when message IDs are available. [Channels and filters](WORKFLOWS.md) covers invitations, list limits, input history and moderation.

## Commands

| Command | What it does |
| --- | --- |
| `/help` | Show the command list on Network |
| `/list [phrase]`, `/join #channel`, `/part` | Browse, join or leave a channel |
| `/accept [#channel]`, `/decline [#channel]` | Handle an invitation |
| `/query nick` | Open a private chat. Use `/part` to close it |
| `/msg target text`, `/notice target text`, `/me waves` | Send a message, notice or action |
| `/reply [id] text`, `/react [id] emoji`, `/unreact [id] emoji` | Target a known message ID or the latest identified message on the current page |
| `/typing on`, `/typing off` | Share or stop sharing typing activity |
| `/older`, `/newer`, `/latest` | Page through the conversation or search results |
| `/export`, `/clearhistory`, `/retention` | Export a log, request deletion or cycle through log size limits |
| `/mute [target]`, `/unmute [target]` | Silence or restore alerts in a chat |
| `/ignore nick`, `/unignore nick` | Hide or restore incoming activity from a nickname |
| `/highlight phrase`, `/unhighlight phrase`, `/filters` | Manage custom highlights or list all filters |
| `/nick newname`, `/whois nick` | Change nick or request information |
| `/away [reason]` | Set an away message or return when given no reason |
| `/topic [text]` | Query or set the current channel topic. Use `/topic -` to clear it |
| `/mode [flags [argument]]` | Inspect or change the current channel modes |
| `/invite nick`, `/kick nick [reason]` | Invite or remove a member |
| `/op nick`, `/deop nick`, `/voice nick`, `/devoice nick` | Change channel privileges |
| `/ban mask`, `/unban mask`, `/mode +b` | Set, remove or list bans |

## Packaging and testing

To build a signed local macOS bundle, choose a new output directory.

```sh
build/gyr build --locked --release --bundle examples/irc_chat -o 'build/Gyr IRC Desktop.app'
```

Run the interaction checks without a display or public network. The GUI group uses temporary storage. The IRC group tests concurrent connections, SASL, interrupted sends and reconnects against private TLS peers.

```sh
build/gyr run --locked examples/irc_chat -- --headless
./test/run.sh gui irc test/irc
```
