# Discord applications in Gyr

`discord` is a Tier 3 package for bots, signed HTTP interactions, webhooks and OAuth2 applications on Linux, macOS and Windows. It uses Gyr's HTTP, TLS and WebSocket implementations. Only the optional encrypted voice provider needs native libraries.

## Try a bot

Build the [ping example](../../examples/discord_ping/README.md) from the repository root. This prints the registration JSON for `/ping`, `/echo` and `/status` without using credentials or a network.

```sh
build/gyr run --locked examples/discord_ping -- --dry-run
```

To connect, create a test application in the [Discord Developer Portal](https://discord.com/developers/applications). Leave **Interactions Endpoint URL** empty for Gateway delivery. Set `DISCORD_APPLICATION_ID` to the decimal application ID, `DISCORD_TOKEN` to its raw bot token and `GUILD_ID` to a test server ID. Keep tokens out of command arguments and source control. Open the **Server bot and commands** link from the first command before registering.

```sh
build/gyr run --locked examples/discord_install
build/gyr run --locked examples/discord_ping -- --register-guild "$GUILD_ID"
build/gyr run --locked examples/discord_ping
```

Type `/ping` and click **Ping again**. Registration creates or updates the listed commands. Restarting the process leaves registrations alone.

| Example | What it demonstrates |
|---|---|
| [Ping](../../examples/discord_ping/src/main.gyr) | Gateway commands, typed options, buttons and deferred replies |
| [Abyss Run](../../examples/discord_dive/README.md) | A private submarine game with turn-specific buttons, sonar, in-place updates and personal bests |
| [Interactions](../../examples/discord_interactions/README.md) | Signed POSTs, a modal and private Markdown previews without a bot token at runtime |
| [Tickets](../../examples/discord_tickets/README.md) | A bounded ticket queue, private replies and server-specific authorization |
| [Moderation](../../examples/discord_moderation/README.md) | A slash command and a user context menu sharing a read-only member report |
| [Install](../../examples/discord_install/README.md) | Server, user and command-only installation links |
| [Webhook](../../examples/discord_webhook/README.md) | A notification sender with offline preview and verified HTTPS |
| [Voice](../../examples/discord_voice/README.md) | Joining a voice channel, sending an encrypted chime and leaving |
| [Music](../../examples/discord_music/README.md) | Operator-only `/play` and `/stop` commands for a configured local WAV file |

## Add to a project

Use `gyr lib add discord` in a host project. The relevant parts of `gyr.toml` are below. The example allows one Gateway connection and three concurrent HTTPS connections.

```toml
[deps]
discord = { lib = "discord" }

[std]
features = { net = ["tls"] }

[memory]
tls = { connections = 4 }
```

Define the application's state and a public `handle` function in the same module. The command table drives both registration and dispatch.

```gyr
use discord
use discord.cli
use discord.commands

enum Route { Ping }
struct App { count: u64 }

const COMMANDS: [commands.Command<Route>; 1] = [
    commands.slash(Route.Ping, "ping", "Check the connection"),
]

pub async fn handle(app: &mut App, ctx: &mut discord.Context) -> Result<(), discord.Error> {
    match ctx.command(&COMMANDS)? {
        Route.Ping => {
            app.count +%= 1
            await ctx.reply_fmt("Pong #{}", app.count)
        }
    }
}

async fn main() {
    var app = App { count: 0 }
    await cli.run(&mut app, &COMMANDS)
}
```

`discord.cli.run` supplies the example flags and prints errors without credentials. With your own argument parser, use `discord.bot_from_env()` or `discord.bot(token, application_id)`, then `await bot.run(&mut app)`. Use `bot.run_with_roots` for a caller-supplied sequence of trusted DER certificates.

### Deploy commands

- `--dry-run` validates the table and prints its global registration JSON. With `gyr run`, put the example arguments after `--`.
- `--register-guild ID` and `--register-global` validate the table and upsert commands one at a time. Earlier successful requests remain in effect if a later request fails.
- **`--sync-guild ID` and `--sync-global` replace the whole command list for this application in that scope.** Commands omitted from the table are deleted. See [application command registration](https://docs.discord.com/developers/interactions/application-commands).
- For deployment from a separate process, `discord.register` takes one definition and `discord.sync` takes the entire table. Both accept a REST client and an optional bearer credential. Pass `Some(guild)` for a test server or `None` for global deployment.

For typed arguments, `discord.args<Echo>(ctx, &mut scratch)` decodes a record. Use `Option<T>` for optional fields, `#[name("wire-name")]` for renamed fields and typed IDs such as `model.UserId` for entity options. `commands.derive<T>` writes definitions to caller-provided arrays. Explicit definitions support groups, subcommands, choices, constraints, localization and autocomplete. `ctx.checked_command(&COMMANDS, &mut scratch)` also checks the received option values against the table. [Tests show both approaches](tests/commands_typed.gyr).

## Respond to an interaction

Both transports call the same `handle`. Inspect `ctx.input()?` for the kind, actor, optional guild and channel, command name, component or modal ID and raw data. Check authorization at the point of use, including on every button click and modal submission. Command defaults control visibility and can be overridden by administrators.

- For a quick response, use `await ctx.reply("Pong!")`, `ctx.reply_ephemeral`, `ctx.reply_fmt` or `ctx.respond(&msg)`. Text and rich messages suppress mentions by default. Raw callbacks need their own mention policy.
- For longer work, first call `(await ctx.defer_ephemeral())?` or `(await ctx.defer_reply())?`. Finish with `ctx.edit_reply` or `ctx.edit_response`. Send more results with `ctx.followup` or `ctx.followup_message`.
- `ctx.get_reply()`, `ctx.edit_reply(text)`, `ctx.edit_response(&msg)` and `ctx.delete_reply()` address the original response. Pass `followup = Some(message_id)` to target a follow-up. Copy any IDs you need from `ctx.response()` before sending another request.
- For components, use `ctx.update_message` to replace the source message, `ctx.defer_update` to acknowledge an edit or `ctx.show_modal` to open a form. For autocomplete, pass choices to `ctx.autocomplete`.
- An initial response is due within three seconds. The token lifetime is 15 minutes. The library counts queue time and rejects invalid response kinds, duplicate acknowledgements and expired operations. An ambiguous write failure consumes the acknowledgement, since it may have reached Discord. See [interaction responses](https://docs.discord.com/developers/interactions/receiving-and-responding).

Build rich responses with `discord.message`, `discord.embed`, `discord.modal` and the [component builders](src/components/components.gyr). Builders borrow text, files, embeds, menu entries and poll answers through serialization. Add files with `msg.attach(messages.file(...))`. The [payload encoder](src/messages/attachments.gyr) selects JSON or multipart automatically. Set `msg.nonce` only for channel message creation. The [builder tests](tests/messages.gyr) show polls, files, explicit mention lists and edits.

### Signed HTTP

Choose one [interaction delivery method](https://docs.discord.com/developers/interactions/overview) per application. The [HTTP example](../../examples/discord_interactions/src/main.gyr) runs behind a TLS reverse proxy and needs only `DISCORD_APPLICATION_ID` and the hexadecimal `DISCORD_PUBLIC_KEY` to serve interactions. Keep the system clock synchronized and preserve the signed body bytes and headers unchanged.

Create one `discord.endpoint(app_id, public_key)?` per application. After routing a complete POST to the interaction path, call `await discord.handle_http(&mut endpoint, &mut app, &mut api, &mut stream, &request)`. It checks Ed25519 signatures, a five-minute timestamp window and the application ID, handles PING, and writes the HTTP response. A deferral is flushed before the handler continues. Log returned failures locally and avoid sending a second response. For token-only follow-ups, create the REST client with an empty bot token and trusted roots.

The endpoint and Gateway inbox each remember the most recent 128 interaction IDs. Store durable idempotency keys alongside irreversible work across restarts or multiple processes.

## Gateway events and state

The default subscribes to interactions with zero intents. Set `bot.events = true` and choose the necessary `bot.intents` to receive other dispatches, or pass `intents` and `events` to `cli.run`. Enable any required privileged intents in the Developer Portal. Use `ctx.interaction().is_none()` to separate events from commands. Decode `ctx.event_data(&mut scratch)?` with `wire.scratch(&mut bytes)`. Unknown events retain their JSON under `model.Event.Other`. [The integration handler](client_tests/src/flow/flow.gyr) handles both commands and message deletion.

`discord.model` uses distinct IDs for users, channels, messages, guilds and other resources. The ID's `.value` is a `u64`. Borrowed model and JSON views expire with their input, JSON nodes and scratch. Keep those views within the handler. To retain data, copy selected values or use `cache.new<U, G, C, M, L>()` and `cache.observe`. The first four capacities bound users, guilds, channels and messages. The last bounds the bytes of content per message. A zero capacity disables a table. Eviction can remove relationships used for invalidation.

`permissions.base` combines guild roles. `permissions.channel` applies overwrites and timeouts using complete guild, channel and member data. For threads, supply the parent channel. Check action-specific requirements such as role hierarchy or private-thread membership separately. Avoid granting access on incomplete data. See [Discord permissions](https://docs.discord.com/developers/topics/permissions).

### Concurrency and limits

The [Gateway driver](src/gateway/run.gyr) uses v10 JSON over verified WSS without compression. It handles heartbeat ACKs, resumable sessions, jittered reconnects and shard identification limits. The reader copies events before returning to the socket. Two interaction workers and one ordered event worker share the app and rate-limit state on the cooperative executor. Handlers can interleave at every `await`. Reserve shared state before suspending and keep blocking work off that executor. Send operations on one context share its buffers and acknowledgement, even through copies. Await each operation before starting the next or it returns `Error.Busy`.

| Resource | High-level limit or behavior |
|---|---|
| Gateway frame data and event queue | 1 MiB per buffer, 65,536 JSON nodes per parser |
| Interaction queue and worker input | 128 KiB per buffer, 16,384 JSON nodes per parser |
| Pending work | Up to 32 entries in each queue, subject to the byte limits |
| Context request and response buffers | 64 KiB each. For larger Gateway uploads, use `respond_into` with your own buffer |
| Signed HTTP | 128 KiB input budget plus timestamp space and 64 KiB inline output |
| Outbound Gateway commands | One pending command, maximum 4,096 bytes. `gateway.send_command` waits for the local write |

Full and oversize queues drop new arrivals to keep heartbeats running. Inspect `bot.stats` and `bot.last_error` and set `bot.log_errors` for stderr diagnostics. `ctx.stop()` requests shutdown. Use `gateway.run` with caller-sized buffers and `client.inbox` to choose another memory budget.

One `Bot` drives one shard. Set `shard_id` and `shard_count` explicitly. For coordinated startup on one executor, share the REST client and `gateway.limiter(&info, gateway.now_ms(), ordered = true)` from `discord.discover` across calls to `discord.drive` with separate sessions and bots. Start all shards from zero and budget one TLS connection per shard plus simultaneous REST calls. Separate processes must coordinate session starts and rate limits externally. See [Discord's Gateway documentation](https://docs.discord.com/developers/events/gateway).

## REST, webhooks and OAuth2

Use `ctx.http_client()` in a handler or `rest.client(token, anchors)` elsewhere. Helpers return the byte count in a caller-supplied response buffer. Parse only the written prefix. `ctx.response()` borrows the last successful context request's body until the next request. `discord.request`, `discord.built`, `discord.decoded` and `discord.command_result` adapt module errors for `?` in handlers.

- Typed helpers cover commands, channels, messages, roles, member moderation, interaction callbacks and follow-ups. `rest.get_gateway` performs unauthenticated discovery. For [message history](https://docs.discord.com/developers/resources/message#get-channel-messages), supply one `rest.Cursor` and a limit of 1–100 to `rest.list_messages`. `rest.add_reaction` and `rest.remove_reaction` accept an unescaped Unicode emoji or `name:id`. See [the resource tests](rest_tests/src/resources.gyr).
- For other endpoints, `rest.route` accepts a method and a relative path such as `"/users/@me"`. `rest.request` uses verified HTTPS at `discord.com/api/v10`. Use `rest.Auth.None` for public routes. Keep paths, raw responses, interaction data and credentials out of logs.
- Reuse the client to retain learned rate-limit buckets. Convenience calls open a fresh connection. For persistent connections pair `rest.connect` with one `rest.session()` and `rest.exchange`. Close the connection when finished or after the session stops being reusable.
- The default request deadline is 15 seconds. The scheduler accounts for global limits and [Discord bucket headers](https://docs.discord.com/developers/topics/rate-limits). Only explicit HTTP 429 refusals are retried, at most twice by default. Ambiguous writes and redirects are never replayed automatically. `rest.Error.Api(a)` exposes status, numeric code and error body length.
- For incoming webhook URLs, use `webhook.from_url` and `webhook.send` with an empty bot token. Treat the URL like a password. For [webhook events from Discord](https://docs.discord.com/developers/events/webhook-events), use `webhook.receive` and acknowledge valid deliveries with an empty HTTP 204. Interaction PING responses follow a different protocol.
- `oauth` covers installation URLs, authorization code exchange, PKCE, refresh, client credentials and revocation. Generate separate random values for state and verifier. Store them in the initiating user's session, validate the redirect with `oauth.callback` and consume the state exactly once. Keep client secrets and tokens server-side. See [the OAuth tests](tests/oauth.gyr).

## Voice

`discord.voice` coordinates Gateway voice state, a separate voice WebSocket, UDP discovery and timed Opus playback. A `voice.Source` supplies one 20 ms, 48 kHz stereo Opus frame at a time. The optional [DAVE provider](src/voice/dave/dave.gyr) uses Discord's libdave and libsodium. The [voice example](../../examples/discord_voice/README.md) uses [discord.voice.opus](src/voice/opus/opus.gyr) and libopus to encode a chime. The provider sends only encrypted media. Audio capture and incoming audio playback are outside the sender's scope. See [Discord voice connections](https://docs.discord.com/developers/topics/voice-connections).

## Test offline

```sh
build/gyr test --locked lib/discord/tests
./test/run.sh discord
```

The second command includes the example CLIs and verified loopback HTTPS, WSS, signed HTTP and UDP exchanges. It uses test identities, ephemeral ports and bounded waits. No Discord account or native voice dependency is required.
