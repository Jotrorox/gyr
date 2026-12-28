# Private member inspection

Run `/inspect user:@member` in a server or open a member's **Apps** menu and choose **Inspect member**. Both commands reply privately with the account creation date, server join date, role count, any pending membership screening, and timeout information.

The report uses the [resolved data](https://docs.discord.com/developers/interactions/receiving-and-responding#resolved-data-structure) in that interaction. Missing dates and timeout information are marked as unavailable. The bot keeps no member cache and makes no changes to members, roles or messages.

## Try it offline

From the repository root, run the tests and preview the registration payload. Neither command needs credentials. The `--` separator passes `--dry-run` to the example.

```sh
build/gyr test --locked examples/discord_moderation
build/gyr run --locked examples/discord_moderation -- --dry-run
```

## Run in a test server

1. Create a test application in the [Developer Portal](https://discord.com/developers/applications). Install it in your server with the `bot` and `applications.commands` scopes. Leave the Interactions Endpoint URL empty for [Gateway delivery](https://docs.discord.com/developers/interactions/overview). No privileged intents or moderator permissions are needed for the bot.
2. Provide the application's decimal ID as `DISCORD_APPLICATION_ID`, its bot token as `DISCORD_TOKEN` and the test server's decimal ID as `GUILD_ID` in your environment. Keep the token private.
3. Register the two commands once. Other command names in the server stay in place.

```sh
build/gyr run --locked examples/discord_moderation -- --register-guild "$GUILD_ID"
```

4. Start the bot. Restarting it does not change registration.

```sh
build/gyr run --locked examples/discord_moderation
```

The commands default to members with **Timeout Members** (`MODERATE_MEMBERS`). Server administrators can change command visibility, so [the handler](src/inspection/inspection.gyr) also checks the invoking member's [channel permissions](https://docs.discord.com/developers/topics/permissions) every time. It accepts Timeout Members or Administrator. It denies direct messages and missing or malformed permissions even if the application or the selected member has elevated access.
