# Play a chime in a Discord voice channel

This one-shot bot joins a guild voice channel, plays four notes, sends the five
trailing silence frames and leaves. It deafens itself and sends audio only.
Only `--play` logs in. Use a test channel where people expect to hear it.

## Native libraries

The optional adapters in this example load three shared libraries. Match the
architecture of the executable and the names in [gyr.toml](gyr.toml).

| Library | Purpose |
| --- | --- |
| [Discord libdave 1.3.0](https://github.com/discord/libdave/releases/tag/v1.3.0%2Fcpp) | DAVE protocol 1 and end-to-end media encryption. Older releases have incompatible C APIs. |
| [libsodium](https://doc.libsodium.org/secret-key_cryptography/aead/chacha20-poly1305/xchacha20-poly1305_construction) | XChaCha20-Poly1305 for the UDP transport |
| [libopus](https://opus-codec.org/docs/opus_api-1.5/group__opus__encoder.html) | Stereo PCM to Opus |

On macOS put `libdave.dylib`, `libsodium.dylib` and `libopus.dylib` beside the
executable. On Linux install `libdave.so`, `libsodium.so` and `libopus.so.0`
on the loader's search path, or adjust the Linux shared library names to the
installed versions. On Windows place `libdave.dll`, `libsodium.dll` and
`opus.dll` beside the executable.

From the repository root, build and run the offline check.

```sh
build/gyr build --locked examples/discord_voice -o build/discord_voice
build/discord_voice --self-test
```

The check encodes the whole chime, creates a DAVE key package, verifies
that a pending group cannot send audio and checks transport encryption
against a fixed result. The separate `build/gyr run --locked lib/discord/voice_tests`
test runs a local TLS WebSocket and UDP peer with a recording provider.
That test needs no native audio libraries or credentials.

## Play once

1. Install the bot in a test guild. Give it [View Channel, Connect and
   Speak](https://docs.discord.com/developers/topics/permissions) in a regular
   voice channel. Join the channel so another DAVE participant is present.
2. Provide `DISCORD_TOKEN` through the process environment. Set the numeric
   `DISCORD_APPLICATION_ID`, `DISCORD_GUILD_ID` and `DISCORD_CHANNEL_ID`.
   Keep the token out of command arguments and source files.
3. Run `build/discord_voice --play`. Allow outbound TLS and UDP. The player
   waits up to 30 seconds for an encrypted voice session. The entire run
   has a 60-second timeout, including the initial join.

## Adapt it

[main.gyr](src/main.gyr) enables the
[`GUILD_VOICE_STATES` intent](https://docs.discord.com/developers/events/gateway),
sends `voice.update_state` through `gateway.send_command` and passes both
`VOICE_STATE_UPDATE` and `VOICE_SERVER_UPDATE` to `voice.observe`. The two
events can arrive in either order. Create a fresh `voice.Join` for every
move. Its session ID and voice token are sensitive and short-lived.

[chime.gyr](src/chime.gyr) shows a `voice.Source`. Each call to `opus` writes
one 20 ms frame of 48 kHz stereo Opus into a `voice.OPUS_MAX` byte buffer and returns
the number of bytes, or zero at EOF. Keep this callback short. Pre-encoded
sources can omit `discord.voice.opus` and libopus.

`voice.play` handles [voice Gateway v8](https://docs.discord.com/developers/topics/voice-connections),
UDP discovery, heartbeats, resume, speaking and frame pacing. It requires a
`voice.Provider` for [DAVE](https://daveprotocol.com/) and authenticated UDP
encryption. Audio waits until the group has live keys. The included
`discord.voice.dave` provider is send-only. By default `dave.new()` silences
libdave's process-wide log sink to keep signaling details private. Pass
`quiet = false` if the host has installed its own sink.
