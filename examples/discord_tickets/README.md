# Private support tickets

`/ticket` opens a private prompt. Choose **Open a ticket**, describe the problem
in the modal, and submit. Run `/ticket` again to review the request. Server
managers use `/tickets` to see the oldest open request in their server. Either
the requester or a manager can choose **Close ticket** to update that message
and free the slot.

## Try it offline

From the repository root, preview the command definitions and test the queue
and permission checks. These commands need no credentials.

```sh
build/gyr run --locked examples/discord_tickets -- --dry-run
build/gyr test --locked examples/discord_tickets/tests
```

## Run in a test server

1. Create a test application in the [Discord Developer Portal](https://discord.com/developers/applications).
   Install it to your server with the `bot` and `applications.commands` scopes.
   Leave the Interactions Endpoint URL empty for Gateway delivery. This
   example needs no privileged intents.
2. Set `DISCORD_APPLICATION_ID` and `DISCORD_TOKEN` in your environment.
   Use the application ID and its bot token. Keep the token out of source
   control, command arguments, and logs.
3. Replace the sample server ID below. Register the two command names once,
   then start the bot. Registration leaves unrelated commands in place.

```sh
build/gyr run --locked examples/discord_tickets -- --register-guild 123456789012345678
build/gyr run --locked examples/discord_tickets
```

## Access and storage

The handler checks server membership on each interaction. Reading the staff
queue or closing another member’s request requires **Manage Server** or
**Administrator** in that same server. Old buttons target the original ticket
ID, even after its storage slot is reused.

The queue holds up to 32 open tickets across all servers, one per member per
server. Each description is limited to 300 characters. The bot disables
mentions and replaces backticks to keep user text inside a code block.
Managers poll with `/tickets`. There are no notifications or persistent
storage. Restarting clears the queue. Earlier private replies can remain
visible in Discord after a ticket closes. Leave secrets out of requests.
