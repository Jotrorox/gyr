# Sachiko

A native Gyr chat bot built on [Twitch](../../lib/twitch/README.md) and
[SQLite](../../lib/sqlite/README.md). It handles commands, raids,
subscriptions, a per-stream death counter and optional video detection.

## Replay a session offline

Build and run from the repository root.

```sh
build/gyr build --locked examples/sachiko -o build/sachiko
build/sachiko
```

With no arguments or `--demo`, the bot uses synthetic chat events, fixed
Helix responses and an in-memory database. It ignores configuration and
credentials. Linux binaries still require the [native credential
libraries](../../lib/twitch/config.md#native-storage) to load. The replay shows a viewer asking how long the stream has been
live, a moderator correcting the death count and an alert for a community
gift. No messages leave the process.

Run the [test script](tests/run.sh) for fixture tests, CLI checks and a
synthetic video worker test. The worker test needs Python 3 and skips when
it is unavailable.

```sh
sh examples/sachiko/tests/run.sh "$PWD/build/gyr" "$PWD"
```

## Connect an independent bot

**Only `--live` connects to Twitch and posts to chat.** Create a separate
configuration, credential profile and database for this example. Do not
reuse a running deployment's files or grants. A rotated refresh token can
invalidate another instance's credentials.

Use a public Twitch client and a bot account you control. Create a private
file such as `$HOME/sachiko.env`. Replace the placeholders and choose the
channels explicitly.

```dotenv
TWITCH_CLIENT_ID=your_client_id
TWITCH_BOT_USERNAME=your_bot_login
TWITCH_CHANNELS=your_channel
TWITCH_SCOPES="user:read:chat user:write:chat moderator:read:followers"
TRUSTED_USERS=
DATABASE_FILE=sachiko.db
DEATH_MODELS_DIR=
```

The [login CLI](../twitch_login/README.md) asks you to sign in as the
configured account and saves the grant in your native credential store.
On macOS, use the [signed build](../twitch_login/README.md#macos-keychain-access)
for both programs to keep Keychain approvals across rebuilds.

```sh
build/gyr build --locked examples/twitch_login -o build/twitch_login
build/twitch_login login --env "$HOME/sachiko.env"
build/twitch_login validate --env "$HOME/sachiko.env"
build/sachiko --live "$HOME/sachiko.env"
```

Omit the path to use `.env` in the working directory. Process environment
variables take priority. Login and channel names use Twitch logins. A
leading `#` on a channel is optional. This example accepts up to four
channels separated by commas. Stop with Ctrl+C or SIGTERM.

The bot validates the configured account and chat scopes before joining.
Its [EventSub reader](../../lib/twitch/eventsub.md) checks the token again
at least hourly. A 401 triggers a refresh if a refresh token is available.
Rotated credentials are saved before reconnecting. A second immediate
failure ends the run. For a manually supplied `TWITCH_TOKEN` without a
refresh token, the bot uses that token for the current process only.
Supplying an access and refresh pair seeds an absent native profile only
after successful validation of the account and chat scopes.
A confidential client also needs `TWITCH_CLIENT_SECRET` to refresh.
See [configuration](../../lib/twitch/config.md) for aliases and platform
requirements. The Rust bot's plaintext token file is never read or written.

## Commands

| Command | Behavior |
|---|---|
| `!x`, `!youtube`, `!yt`, `!tiktok` | Post the configured social link |
| `!dc` | Explain that Discord is unavailable |
| `!coinflip`, `!flip`, `!lurk` | Flip a coin or acknowledge a lurker |
| `!uptime` | Report the current live duration or offline status |
| `!followage` | Report calendar years, months and days since following |
| `!deaths` | Show this stream's count or the last recorded count while offline |
| `!deaths+`, `!deaths +`, `!deaths-`, `!deaths -` | Add or subtract one live death, with a minimum of zero |
| `!deaths set N` | Correct the current count to an unsigned 32-bit integer |

Only the broadcaster, moderators and trusted logins can change the counter.
They also bypass the sliding command limit. Each viewer has an independent
window in each channel. Unauthorized, disabled and unknown commands consume
no slots. For `!followage`, the account needs the
`moderator:read:followers` scope and must be the broadcaster or a moderator.
An empty lookup is reported as an unknown follow because Twitch can also
hide follower details from accounts without permission.

| Setting | Default | Details |
|---|---|---|
| `BOT_PREFIX` | `!` | Command names ignore ASCII case |
| `TRUSTED_USERS` | Empty | Comma-separated privileged logins. No additional users have privileges by default |
| `COOLDOWN_LIMIT` | `3` | Commands per window, up to 512. Zero disables the limit |
| `COOLDOWN_WINDOW` | `30` | Window duration in seconds |
| `X_URL` | `https://x.com/itssolyana` | Empty disables `!x` |
| `YOUTUBE_URL` | `https://www.youtube.com/@itssolyanaa` | Empty disables both YouTube aliases |
| `TIKTOK_URL` | `https://www.tiktok.com/@itssolyanaa` | Empty disables `!tiktok` |
| `DATABASE_FILE` | `sachiko.db` | Dedicated SQLite file in the working directory |
| `DEATH_MODELS_DIR` | Empty | Set a trusted model directory to enable live category checks and video detection |

## How delivery works

Each room subscribes to `channel.chat.message` and
`channel.chat.notification`. The latter carries raid, subscription,
resubscription, gift, community gift and paid gift-upgrade notices. The
[announcer](src/alerts/alerts.gyr) uses the community gift ID to skip
individual recipients, even if they arrive out of order.

The reader ignores events outside the configured rooms, messages from the
bot and shared events from another source channel. Before each user-token
send, the writer checks the Shared Chat session and skips sends while a
session is active or its state cannot be confirmed. This is a best-effort
guard. The session can still change between checking it and sending.

Command responses use Twitch reply IDs. The writer suppresses identical
consecutive unsolicited announcements for 30 seconds in the same room.
It adds no invisible characters. It spaces attempted sends by 1.5 seconds
and never retries an uncertain write. There are 16 pending lookup slots,
32 outgoing slots and 512 active cooldown entries. Local overruns are logged.

The lookup worker sends owned requests to a dedicated database thread.
The `stream_deaths` primary key combines the channel login and Twitch stream
ID. Reads do not create rows. Reopening the same database retains previous
counts. Use a fresh database because Gyr's SQLite compatibility is partial.

[Optional video detection](DETECTOR.md) checks the live game category every
minute. A stream or category change cancels the previous video worker.
Each detection updates the observed stream ID and queues an announcement.
The `test-video` command works offline with a model and a recording.
