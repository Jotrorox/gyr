# Twitch win counter

The [bot](src/main.gyr) responds to `!ping`, reports the score with
`!wins` and lets a moderator or the broadcaster increment it with `!win`.
The first two commands have five-second cooldowns. The last has a
two-second cooldown. Each timer applies to one author in one channel.

## Run offline

From the repository root with a built Gyr compiler, run the same demo twice
to see the win count survive a restart.

```sh
build/gyr build --locked examples/twitch_bot -o build/twitch_bot
build/twitch_bot --demo build/demo-wins.txt
build/twitch_bot --demo build/demo-wins.txt
```

The simulator sends a repeated ping, a denied win, an allowed win and a
score query. It never contacts Twitch. Omit the file argument to start
at zero each time. The file contains one decimal count. Each successful
increment replaces the file atomically. Use a separate file per channel
and run only one writer at a time. An invalid existing score stops startup.

## Join a channel

1. [Register a Twitch application](https://dev.twitch.tv/docs/authentication/register-app/)
   as a public client for device sign-in. Set `TWITCH_CLIENT_ID` in the
   environment and leave `TWITCH_TOKEN` unset.
2. Run `build/twitch_bot channel_login build/wins.txt`. Use the login
   without a leading `#`.
3. Open the displayed Twitch verification URL and enter the short code.
   Sign in as the account that will send replies. Grant `user:read:chat`
   and `user:write:chat`. The bot keeps tokens in memory, refreshes them
   as needed and asks for consent again on the next launch.
4. Send `!ping` from a different account. The bot ignores its own messages.
   Check the moderator command in a channel where you have permission to
   run a bot.

Alternatively, set `TWITCH_TOKEN` to a raw user access token issued for
the same client ID with both scopes. This mode stops if the token expires.
Keep credentials out of command arguments, score files and logs. See
[authentication](../../lib/twitch/auth.md) for a persistent token store
and the [bot guide](../../lib/twitch/bot.md) to add commands.
