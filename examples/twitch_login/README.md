# Twitch login

This CLI uses Twitch's device flow and the current user's native credential
store. It never writes tokens to the working directory. [Register a public
client](https://dev.twitch.tv/docs/authentication/register-app/) and set
`TWITCH_CLIENT_ID` in the environment or a local `.env`. A client secret
is unnecessary for this flow.

```dotenv
TWITCH_CLIENT_ID=your_client_id
TWITCH_BOT_USERNAME=your_bot_login
```

From the repository root, build the CLI and request access to chat.
On macOS, use the [signed build](#macos-keychain-access) in place of
the first command if you want Keychain to recognize future builds.

```sh
build/gyr build --locked examples/twitch_login -o build/twitch_login
build/twitch_login login
build/twitch_login validate
```

Open the Twitch URL and enter the displayed user code. The CLI waits for
authorization and checks the account and requested scopes before replacing
the access and refresh tokens in the native store. The username is optional.
Omitting it selects the client's default profile. Specify it to keep multiple
accounts separate and reject a sign-in as the wrong user.

## macOS Keychain access

If you have an Apple Development identity, run the following command
from a trusted checkout each time you build the CLI.

```sh
sh tools/twitch-macos.sh
build/twitch_login validate
```

For a new profile, run `build/twitch_login login` before validating.
For an existing login, select **Always Allow** when macOS asks whether
`twitch_login` may access the `org.gyr.Keychain` item. **Allow** grants
access just once. Only approve the expected app and item. This choice
is separate from any request to use your signing key.

Use `sh tools/twitch-macos.sh all` to build the CLI and both bots, or
pass `twitch_framework` or `sachiko` to build a single bot. Each program
has its own signing identifier and needs its own approval for a saved
profile. The script signs locally, verifies the signatures and installs
the executables in `build/`. If you have multiple Apple Development
identities, set `TWITCH_SIGN_IDENTITY` to the full SHA-1 fingerprint of
one of them from `security find-identity -v -p codesigning`.

A plain `gyr build` replaces a signed executable with an ad hoc build.
Changing that build, switching signing identities, or recreating a
profile can cause macOS to ask again. See
[Apple's Keychain access guide](https://support.apple.com/en-gb/guide/mac-help/kychn002/mac)
for details on saved approvals.

## Scope selection

`login` defaults to reading and sending chat. Set `TWITCH_SCOPES` in the
configuration or pass a space-separated list to `--scopes`. The command-line
list replaces the configured list. For a read-only chat client use
`build/twitch_login login --scopes "user:read:chat"`.

For a hosted chatbot, [Twitch requires separate
authorizations](https://dev.twitch.tv/docs/chat/authenticating/). The
bot account can authorize the chat and bot scopes together.

```sh
build/twitch_login login --env bot.env --scopes "user:read:chat user:write:chat user:bot"
build/twitch_login validate --env bot.env --scopes "user:bot"
```

The broadcaster can authorize `channel:bot` using a separate username
profile for the same client. A hosted service still needs its own app
access token from a confidential client.

## Sign out

```sh
build/twitch_login logout
```

`logout` first revokes the stored access token, then removes the local
credential. If revocation fails the entry remains available for a retry.
`logout --local` removes the local entry without contacting Twitch.
All commands accept `--env FILE` and operate on the profile selected by
the client ID and username. They leave any manually configured
`TWITCH_TOKEN` or `TWITCH_REFRESH_TOKEN` untouched.

See [configuration and native storage](../../lib/twitch/config.md) for
limits, Linux dependencies and application integration.
