# A Gateway bot in Gyr

Try `/ping` and its **Ping again** button. `/echo` decodes a typed argument and suppresses mentions. `/status` defers a private response, then edits it with the most recent heartbeat latency and the number of commands received in this process.

From the repository root, build and preview the command definitions. This step works offline.

```sh
build/gyr build --locked examples/discord_ping -o build/discord_ping
build/discord_ping --dry-run
```

1. Create an application in the [Developer Portal](https://discord.com/developers/applications). Keep **Interactions Endpoint URL** empty so [Discord delivers interactions over the Gateway](https://docs.discord.com/developers/interactions/overview).
2. Supply `DISCORD_APPLICATION_ID` and `DISCORD_TOKEN` through the process environment. Use the bot token without a `Bot ` prefix. Keep it out of source control, command arguments and logs.
3. Run `build/gyr run --locked examples/discord_install` and open the server bot link for a test server you manage. This example needs no privileged intents.
4. Copy the server ID into `GUILD_ID`. Register the commands once, then start the bot.

```sh
build/discord_ping --register-guild "$GUILD_ID"
build/discord_ping
```

The register command creates or updates the three names in the selected server. It preserves other names and stops if any request fails. Normal startup only connects. After editing a definition, rerun registration. Use `--register-global` instead to deploy globally.

The optional `--sync-guild ID` and `--sync-global` modes **replace all of this application's commands in that scope**. Omitted commands are removed. See [Discord's command API](https://docs.discord.com/developers/interactions/application-commands).

See [the handler](src/main.gyr) and the [library guide](../../lib/discord/README.md) to add another command or handle other events.
