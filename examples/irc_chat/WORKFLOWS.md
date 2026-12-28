# Finding channels and managing conversations

## Join a channel

Select **Channels** on the Network tab or enter `/list`. The browser shows channel names, user counts and topic previews as the server responds. Type in **Name or topic** to filter the displayed rows. Select **Join** to open a conversation or **Back** to return to the transcript.

The browser keeps up to 1,024 matching rows. Use **Refresh** with a narrower filter, or enter `/list music`, to search the full stream of names and topics for a phrase. Filtering takes place on your computer. The server decides which channels it lists and may rate-limit repeated requests. Refresh becomes available when the list finishes or a request has been idle for a minute.

Invitations display the sender and channel. Select **Join** or **Decline**, or enter `/accept #channel` or `/decline #channel`. Without a channel name these commands act on the first pending invitation. Declining dismisses the invitation locally. The app keeps up to eight pending invitations per network and waits for the server to confirm a new membership.

## Write a message

- Type the beginning of a nickname or command and press **Tab**. Press **Tab** again to cycle through matches. At the start of a message a completed nickname gets a colon and space. In a sentence, `@ni` keeps the leading `@`.
- Press **Up** and **Down** to recall the last 12 entries for this conversation. Returning to the newest position restores the draft you were typing. This history stays in memory. It excludes service conversations, messages directed to services, `/mode`, keyed joins and entries longer than 512 bytes.
- Select a nickname to open a private chat. Right-click a channel member for private chat, WHOIS, ignore, voice, operator, kick and nickname-ban actions. **Ban nickname** requests a `nick!*@*` ban. The server checks your permissions. WHOIS results appear on Network.

## Customize alerts

Each network has separate preferences. Use `/filters` to see your current lists on Network.

| Command | Behavior |
| --- | --- |
| `/ignore nick`, `/unignore nick` | Hide incoming chat, service notices, reactions, typing and invitations from that nickname. Nickname matching follows the server's case rules. Previously displayed messages remain visible. |
| `/highlight release day`, `/unhighlight release day` | Treat a matching phrase like a nickname mention. Matching ignores case and IRC formatting. |
| `/mute [target]`, `/unmute [target]` | Silence highlights, mention counters and desktop alerts for a channel or private chat. Omit the target to change the current tab. Incoming messages remain in the transcript. |

Each list accepts up to 32 entries of at most 128 UTF-8 bytes apiece. Saving the server profile also saves these lists. Nickname rules follow the literal nickname, so changing nicknames can change who matches a rule.
