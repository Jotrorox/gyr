# Twitch configuration and native credentials

`config.load()` reads `.env` in the working directory and applies process
environment overrides. A missing file is fine. Other I/O errors fail the
load. Use `config.load("path/to/bot.env")` for another file or
`config.load("")` for the process environment alone.

```dotenv
TWITCH_CLIENT_ID=your_client_id
TWITCH_BOT_USERNAME=your_bot_login
TWITCH_CHANNELS=first_channel,second_channel
BOT_PREFIX=!
TWITCH_SCOPES="user:read:chat user:write:chat"
```

| Variable | Owned field | Behavior |
| --- | --- | --- |
| `TWITCH_CLIENT_ID` | `client_id` | Up to 128 bytes |
| `TWITCH_CLIENT_SECRET` | `client_secret` | Only for confidential clients, up to 1024 bytes |
| `TWITCH_TOKEN` or `TWITCH_ACCESS_TOKEN` | `token` | Raw access token, optional leading `oauth:` removed |
| `TWITCH_REFRESH_TOKEN` | `refresh_token` | Raw refresh token, up to 1024 bytes |
| `TWITCH_BOT_USERNAME` | `username` | Lowercase login or empty for a default profile |
| `TWITCH_CHANNELS` | `channels` | Commas or spaces separate up to 100 unique logins. Leading `#` is optional and uppercase is folded |
| `BOT_PREFIX` or `TWITCH_PREFIX` | `prefix` | Defaults to `!`, up to 32 bytes |
| `TWITCH_SCOPES` | `scopes` | Space-separated, up to 4096 bytes. Defaults to `user:read:chat user:write:chat` |

`config.username(name)` checks a bare login and returns an owned lowercase
value. It accepts 1–64 ASCII letters, digits or underscores. Remove any
channel marker (`#`) before calling it.

The parser accepts one assignment per line with optional `export`, single
or double quotes, and comments after whitespace. Inside double quotes,
`\\` and `\"` escape a backslash or quote. There is no shell evaluation or
variable substitution. Later assignments in a file override earlier ones.
In the process environment, `TWITCH_TOKEN` and `BOT_PREFIX` take priority
over their aliases. Files are bounded at 64 KiB, individual parsed values at
8 KiB and logins at 64 bytes. Invalid or oversized settings return an error.

`config.parse(text)` parses supplied bytes without inspecting the process.
Pass `true` as its second argument to also apply environment overrides.
For application-specific settings, read once with
`config.read(path, &mut buf)`, then pass the returned prefix to
`config.get(text, name, &mut out)` for a file lookup or
`config.value(text, name, &mut out)` for an environment override followed
by a file lookup. Both distinguish a missing key from an explicit blank
value, which returns `Some(0)`.

## Native storage

Use the [device sign-in CLI](../../examples/twitch_login/README.md) to
populate a native credential entry. The CLI reads the client ID and
username from the same configuration as your application. Loading
settings alone never prompts for access to a credential store.

```gyr
use twitch.auth
use twitch.common.Error
use twitch.config
use twitch.keychain
use twitch.transport

async fn check(roots: &[u8]) -> Result<auth.Identity, Error> {
    let s = config.load()?
    let pair = keychain.load(&s.client_id, &s.username)?
    var c = transport.client(&s.client_id, &pair.access_token, roots)
    let id = (await auth.validate(&mut c))?
    auth.verify_user(&id, &s.username, &s.scopes)?
    Ok(id)
}
```

`keychain.save(client_id, &pair, username)` stores both tokens in one
entry. Use the same names for `load` and `delete`. An omitted username
selects a separate default profile. To save rotations with a managed
bot, pass `var store = keychain.store(client_id, username)` by mutable
reference as the bot's token store. The store borrows both names.
`expires_in` is the original lifetime returned by Twitch. Validate the
token to learn how much time remains. [Authentication](auth.md) describes
token validation, refresh and revocation.

The underlying [Gyr native store](../../docs/storage.md#native-credentials)
uses macOS Keychain, Windows Credential Manager or Linux Secret Service.
On Linux, binaries using this store need `libsecret-1.so.0`,
`libglib-2.0.so.0` and an available session provider. Native operations are
synchronous and may prompt. Missing entries return `Error.NotFound`,
denied access returns `Error.Forbidden` and an unavailable provider
returns `Error.Io`. No error enables a plaintext fallback.

On macOS, [sign the example programs locally](../../examples/twitch_login/README.md#macos-keychain-access)
to keep Keychain approvals across rebuilds. For your own application,
keep its signing identity and unique identifier stable across versions.

For a headless deployment, supply credentials explicitly through the
process environment and use an application-owned store for refreshes.
Keep secrets out of source control and logs. Formatting a whole
`Settings` or `Tokens` value redacts its contents. Individual fields
still contain readable secrets.
