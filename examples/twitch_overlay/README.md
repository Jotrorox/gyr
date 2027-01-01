# Twitch chat overlay

Run this native chat window from the repository root with a built Gyr compiler. It uses the [desktop graphics backend](../../docs/desktop.md) for your host.

```sh
build/gyr build --locked examples/twitch_overlay -o build/twitch_overlay
build/twitch_overlay --demo
```

With no arguments or with `--demo`, the window displays sample messages, a PNG star emote and a timed raid alert from [twitch.mock](../../lib/twitch/src/mock/mock.gyr). This mode works offline.

For live chat, set `TWITCH_CLIENT_ID` and `TWITCH_TOKEN` in the environment. Use the raw user access token for that client with the `user:read:chat` scope. The overlay never sends messages. Supply the channel login without a leading `#`.

```sh
build/twitch_overlay channel_login
```

Press **G** to hide the header and switch to green behind the messages. Capture the window contents in your streaming software and apply a green chroma key. Press **G** again to restore the normal view. **Backspace** clears the local chat history. **Escape** closes the window.

## Emotes and alerts

Native Twitch emotes load on demand. Run `build/twitch_overlay channel_login --providers` to also load global and channel catalogs for Twitch, 7TV, BetterTTV and FrankerFaceZ. This option shares the broadcaster ID with those services. Only Twitch receives the Twitch token. Catalogs apply to new messages as each download completes.

The [image loader](src/images.gyr) caches the first 256 distinct image requests in a single texture atlas. It accepts PNG, APNG, GIF and WebP files up to 64 KiB and 64 × 64 pixels, including WebP-only 7TV emotes. Animations display their first frame. Unsupported, unavailable and additional emotes remain readable as text. See [emote matching and downloads](../../lib/twitch/emotes.md).

A raid triggers a six-second alert. If the signed-in user owns the channel, the example enables additional [EventSub alerts](https://dev.twitch.tv/docs/eventsub/reference/channel) based on the token's scopes.

| Scope | Alerts |
|---|---|
| `moderator:read:followers` | Follows |
| `channel:read:subscriptions` | Subscriptions, resubscriptions and gifts |
| `bits:read` | Cheers |
| `channel:read:redemptions` or `channel:manage:redemptions` | Custom reward redemptions |

## How it works

The [example](src/main.gyr) runs the window, image loading and Twitch listener on the same executor. It drains pending events into the [overlay view](../../lib/twitch/overlay.md) before redrawing. The view holds 32 rows, with up to four lines shown per message. It handles [message deletion, user history clears and room clears](https://dev.twitch.tv/docs/chat/send-receive-messages/). A dropped connection or queue overflow clears the history because a moderation event may have been missed.

Run the decoder, role, color, image, history and moderation checks without opening a window or connecting to Twitch.

```sh
build/twitch_overlay --headless
```
