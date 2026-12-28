# Twitch sign-in

[Register a Twitch application](https://dev.twitch.tv/docs/authentication/register-app/).
Use a public client for a desktop application or game. Keep a confidential
client's secret on its server. The library sends OAuth requests over verified
HTTPS to `id.twitch.tv`. Pass the client ID, a raw token (or `""` before
sign-in), and trusted DER certificates to `transport.client`.

For an interactive example, use the [device sign-in CLI](../../examples/twitch_login/README.md).
The [configuration guide](config.md) covers environment overrides and
native storage for managed bots.

## Device sign-in

For a public client, this function asks a user to grant chat access. Give
the returned pair to your credential store. Keep the pair alive while
`c.token` borrows `&pair.access_token`.

```gyr
use std.fmt
use twitch.auth
use twitch.common.Error
use twitch.transport

async fn sign_in(c: &mut transport.Client) -> Result<auth.Tokens, Error> {
    let scopes: &[u8] = "user:read:chat user:write:chat"
    let d = (await auth.start_device(c, scopes))?
    fmt.println("Open {} and enter {}", &d.verification_uri, &d.user_code)
    await auth.finish_device(c, &d, scopes)
}
```

`finish_device` waits between requests and stops when the code expires.
If your application owns the timer, call `poll_device` once per interval
instead. Start with `d.interval` seconds, keep the same delay for
`DeviceStatus.Pending` and add five seconds on `SlowDown`. Stop on
`Granted(pair)` or an error. Use the same client and scopes throughout.
Never display the private device code.

## Browser sign-in

For [authorization code with PKCE](https://dev.twitch.tv/docs/authentication/getting-tokens-oauth/),
register an exact redirect URI and serve its callback in your application.

1. Call `var req = auth.login(c.client_id, redirect_uri, scopes)?`. Keep the
   client ID, redirect URI and request alive for that login. Use a fresh
   request per attempt and associate it with the initiating browser session.
2. Open `&req.url` in the user's browser. Only this field is public.
3. At the registered callback, pass its raw query string to
   `(await auth.exchange(&mut c, &mut req, query))?`. For a confidential
   client, supply the client secret as the last argument. The library checks
   state and exchanges the code with the original verifier. A valid callback
   consumes the request, including when authorization was denied.

For an app access token on a server, call
`(await auth.client_credentials(&mut c, secret))?`. App tokens have an
empty refresh token. Obtain another app token when required.

## Session ownership

Token grants return owned `auth.Tokens` values. They leave the client
unchanged. Set `c.token = &pair.access_token` after saving the pair securely.
Never log tokens, secrets, full sign-in requests or callback queries.

[Validate](https://dev.twitch.tv/docs/authentication/validate-tokens/) at
startup and hourly while maintaining a session. `(await auth.validate(&mut c))?`
checks the client ID and returns an owned identity. For a user session,
require a nonempty `user_id` and check the expected account. Check permissions
with `auth.has_scope(&id, auth.READ_CHAT)` or any exact
[scope name](https://dev.twitch.tv/docs/authentication/scopes/). End sessions
that rely on an invalid token. For explicit sign-out,
`(await auth.revoke(&mut c))?` [revokes the token](https://dev.twitch.tv/docs/authentication/revoke-tokens/)
and clears this client's token view. Remove any saved credentials too.

For one caller, use `(await auth.refresh(&mut c, &pair.refresh_token))?`
when the token is rejected. Supply the original token bytes. The library
form-encodes them. Pass the client secret as the final argument for a
confidential client. [Refresh tokens can rotate](https://dev.twitch.tv/docs/authentication/refresh-tokens/).
Save both returned values together before installing the replacement.
A rejected refresh requires a new sign-in.

For several callers on one executor, route refreshes through one
`var s = auth.session(client_id, pair)` per account. The session borrows the
client ID. Each request uses its own client with a snapshot from
`auth.current(&s)?` and records `let generation = s.generation` before
awaiting any work.

1. On a 401, call `(await auth.renew(&mut c, &mut s, generation))?`.
   Confidential clients also pass their secret. A stale generation reuses
   the rotation already in progress or completed. A busy owner returns
   `Error.Busy`. Let the owner finish before checking again.
2. Call `auth.persist(&mut s, save)?` with a synchronous
   `fn(&auth.Tokens) -> Result<(), Error>` that atomically saves the pair.
   If storage fails, retry `persist` with the pending pair. `current` stays
   unavailable until storage succeeds.
3. Install a fresh snapshot and validate it before resuming the session.
   The library never automatically replays writes.

Let the owner finish a refresh once started. Cancellation or an ambiguous
network failure can lose a single-use token. Restart sign-in if necessary.

## Bounds

OAuth forms and authorization URLs fit in 8192 bytes. Responses use at most
16384 bytes and 256 JSON nodes. A token can occupy 1024 bytes and an
identity can hold up to 128 scopes of 64 bytes each. Out-of-capacity
operations report `Error.Limit`. [The tests](tests/auth.gyr) use scripted
responses and require no account or network.
