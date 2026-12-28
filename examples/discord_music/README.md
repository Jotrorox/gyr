# Discord music bot

One operator can use `/play` to play a local WAV file in a fixed guild voice
channel and `/stop` to cancel a join or end playback early. Each run starts
from the beginning. The bot leaves after playback and stays online for the
next request. Replies are ephemeral. The commands accept no arguments.

## Check it offline

The [song package](song/src) and its tests use pure Gyr. These commands
need no Discord credentials or native audio libraries.

```sh
build/gyr check --locked examples/discord_music
build/gyr test --locked examples/discord_music/tests
```

For the executable, install [libdave 1.3.0, libsodium and libopus](../discord_voice/README.md#native-libraries).
Use the shared library names in [gyr.toml](gyr.toml). On macOS and Windows
put the libraries next to the executable.

```sh
build/gyr build --locked examples/discord_music -o build/discord_music
build/discord_music --dry-run
export DISCORD_MUSIC_FILE="$HOME/Music/track.wav"
build/discord_music --check
```

`--dry-run` prints the two command definitions. `--check` opens the configured
file, initializes the native provider and encodes the whole track offline.
Use a regular local RIFF WAV file with signed 16-bit little-endian PCM,
48 kHz, stereo, up to 10 minutes long. The player reads 20 ms at a time,
halves the amplitude and pads a short final frame with silence. It holds
the file open until shutdown. Restart the bot to change tracks.

## Deploy to one guild

Install the application with the [bot scope](https://docs.discord.com/developers/interactions/application-commands)
and grant [View Channel, Connect and Speak](https://docs.discord.com/developers/topics/permissions)
in a regular voice channel. Use [Gateway interaction delivery](https://docs.discord.com/developers/interactions/receiving-and-responding)
and leave the application's Interactions Endpoint URL empty.

Supply these environment variables to the bot process.

| Variable | Value |
| --- | --- |
| `DISCORD_TOKEN` | Bot token from a secret store |
| `DISCORD_APPLICATION_ID` | Numeric application ID |
| `DISCORD_GUILD_ID` | Server where the commands are registered and accepted |
| `DISCORD_CHANNEL_ID` | Voice channel where the bot will play |
| `DISCORD_OPERATOR_ID` | User ID allowed to issue both commands |
| `DISCORD_MUSIC_FILE` | Path to the local file checked above |

Run `build/discord_music --register` once to create or update the guild's
`/play` and `/stop` definitions. It leaves other commands alone. Start the
bot separately with `build/discord_music --run`. Only these two flags
contact Discord.

Join the configured voice channel before invoking `/play`. Playback waits
for an encrypted group with another participant. The bot requests only
the `GUILD_VOICE_STATES` intent, rejects overlapping plays and cancels
playback on a move or voice server replacement. The 10-minute limit keeps
the final status edit inside Discord's
[interaction lifetime](https://docs.discord.com/developers/interactions/receiving-and-responding).
