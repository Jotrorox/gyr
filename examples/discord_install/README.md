# Discord install links

Copy the **Application ID** from your app in the [Developer Portal](https://discord.com/developers/applications). Replace the sample ID and run this from the repository root.

```sh
DISCORD_APPLICATION_ID=1701123456789012345 build/gyr run examples/discord_install
```

This prints four links locally. Pick one that matches the installation contexts enabled for your app. [Discord's installation settings](https://docs.discord.com/developers/resources/application#application-integration-types) determine which links work.

| Link | What it installs |
| --- | --- |
| Developer Portal defaults | Your configured scopes and permissions |
| Server bot and commands | A bot requesting zero additional permissions, plus commands |
| Server commands only | Commands in a server |
| User commands | Commands on a user account |

To request bot permissions, pass a permission bit mask to `oauth.install_url`. Use `guild = Some(guild_id), lock_guild = true` to restrict the server picker. Installation and command registration are separate steps.

## Deploy commands with OAuth2

From a trusted server, pass the application ID and client secret to `oauth.credentials`. Request `applications.commands.update` with `oauth.client_credentials`. Parse the response with `json.parse` and `oauth.token`, check the granted scope with `oauth.has_scope`, then pass `bearer = token.access_token()` to `rest.list_commands` or `rest.sync_commands`. Sync replaces the whole command set for the selected server or global scope.

## Request a user grant

1. Register a redirect URI in the Developer Portal. Call `oauth.nonce()` twice and save the two values as a one-time state and PKCE verifier in the initiating user's session.
2. Send the user to `oauth.authorize_url` with the exact redirect URI, state, verifier and required scopes. For example, `identify webhook.incoming` requests a profile and a webhook in a channel the user selects.
3. At the redirect URI, pass the unmodified query string and saved state to `oauth.callback`. It checks the Discord issuer and state before returning a code. Consume the session values once.
4. Exchange the code using `oauth.exchange` with the same redirect URI and verifier. Decode the response with `oauth.token`. Its credential views borrow the response and scratch space. Copy the values you need into private storage before reusing either buffer.

Keep secrets, verifiers and token responses out of logs. See [Discord OAuth2](https://docs.discord.com/developers/topics/oauth2) for supported flows. The [local TLS example](../../lib/discord/oauth_tests/src/main.gyr) exercises code exchange, webhook delivery, refresh, revocation and command deployment with dummy credentials.

```sh
build/gyr run --locked lib/discord/oauth_tests
```
