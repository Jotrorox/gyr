# Send a Discord notification

From the repository root, preview the exact JSON locally.

```sh
build/gyr run examples/discord_webhook -- --dry-run 'Deployment complete'
```

To post to a channel, create an incoming webhook in Discord's channel integration settings. Supply the copied URL through the `DISCORD_WEBHOOK_URL` environment variable. Treat the URL as a password. Run the following command only when you want to send the message.

```sh
build/gyr run examples/discord_webhook -- 'Deployment complete'
```

The example verifies Discord's certificate against the system trust store, suppresses mentions and waits for Discord to confirm delivery. For a forum channel, supply an existing thread as `thread = Some(channel_id)` to `webhook.send` or set `thread_name` with `msg.webhook` before encoding the message. See [Discord webhooks](https://docs.discord.com/developers/resources/webhook#execute-webhook) for channel requirements.
