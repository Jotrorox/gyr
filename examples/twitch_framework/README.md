# Twitch framework example

The [program](src/main.gyr) registers `!ping`, its alias `!p`, a moderator
command `!remind <seconds> <message>`, role-aware `!help` and a raid alert.
With no arguments or with `--demo`, it replays synthetic events offline.
From the repository root, run the following commands.

```sh
build/gyr build --locked examples/twitch_framework -o build/twitch_framework
build/twitch_framework --demo
```

The second ping is on cooldown. The sender lacks moderator permission
for the reminder, so the demo prints three lines.

```text
Pong!
!ping, !help
Welcome, raiders!
```

## Live modes

Only use these modes with accounts and channels you intend to run this
example in. Both modes can send the commands and the raid alert above.

Set `TWITCH_CLIENT_ID`, `TWITCH_BOT_USERNAME` and `TWITCH_CHANNELS` in
a private working directory's `.env` or the process environment. Check
[configuration](../../lib/twitch/config.md) for settings and native runtime
dependencies. On Linux this binary requires the Secret Service libraries
even when replaying offline.
On macOS, [build with a stable signing identity](../twitch_login/README.md#macos-keychain-access)
to keep Keychain approvals across rebuilds.

- For a local bot, [sign in](../twitch_login/README.md) with chat read
  and write scopes, then run `build/twitch_framework --user`. An explicit
  `TWITCH_TOKEN` takes precedence over the stored login.
- For a hosted bot, obtain the [required grants](../../lib/twitch/gateway.md)
  and set `TWITCH_CLIENT_SECRET`. Run `build/twitch_framework --hosted`.
  Keep `framework.conduit.json` in the same private working directory.
  The bot uses source-only delivery. See the [framework guide](../../lib/twitch/app.md)
  for the limitations of user-token sends.
- Create `framework.stop` in that directory for a graceful shutdown.
  Remove it before starting again. Normal shutdown preserves the conduit.
  `build/twitch_framework --cleanup` deletes the example's hosted subscriptions
  and conduit. Use this only when retiring that deployment.
