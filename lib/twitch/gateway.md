# A dedicated EventSub conduit for a chat bot

Use `twitch.gateway` for one sender and an explicit set of channels. It
creates one dedicated, single-shard conduit. Every subscription on that
conduit belongs to this bot. Give each deployment its own state file in
an application-controlled directory. Keep it across restarts.

Use an app access token. The bot account grants the application
`user:read:chat`, `user:write:chat` and `user:bot`. Each broadcaster
grants `channel:bot` or makes the sender a moderator. Check the
[chat authorization requirements](https://dev.twitch.tv/docs/chat/authenticating/)
and obtain the permissions needed by any extra topics separately.

## Choose channels

Resolve logins to numeric IDs with `helix.user` before building the plan.
The following example listens for chat in two rooms, and incoming raids
in one.

```gyr
use twitch.common.Error
use twitch.eventsub
use twitch.gateway

fn subscriptions() -> Result<gateway.Plan, Error> {
    let ids: [&[u8]; 2] = ["12", "13"]
    var p = gateway.plan("42", &ids)?
    let raids = eventsub.raid("12")
    gateway.topic(&mut p, &raids)?
    Ok(p)
}
```

The plan owns its sender and channel IDs and copies each extra subscription.
At most 100 channels and 200 extra topics fit. The extra topics share
65,535 bytes of text storage for types, versions and condition fields.
The plan adds `channel.chat.message` for every room. Additional topics
must identify an allowed broadcaster, including both ends of a raid when
specified. Use the configured sender for a chat topic's `user_id`.

## Start and reconnect

1. Call `let guard = gateway.acquire(path)?`. Keep the file handle for the
   entire run, including startup. Another cooperating process using that path
   receives `Error.Busy`. Close with `file.close(guard)` on all exits.
   The sibling `.lock` file stays in place so processes lock the same inode.
2. Call `let state = (await gateway.start(client, &p, path))?`. A new
   conduit ID is saved atomically with the client ID, sender ID and format
   version. OAuth tokens stay in the application. An existing file must
   match both identities. If Twitch has deleted the saved conduit, startup
   creates a replacement. A changed shard count returns `Error.Busy`.
3. Run `live.listen_shard(client, &state.conduit_id, 0, &mut inbox)`
   alongside the inbox consumer. Use `transport.fork(client)` for the
   consumer's HTTP requests. The listener validates the app token,
   reassigns the shard on a fresh socket and handles requested migrations.
4. On each `live.Update.Connected`, call
   `(await gateway.bind(&mut api, &p, &state))?`. This compares type,
   version and all condition values against enabled subscriptions,
   removing obsolete or duplicate entries and creating missing ones.
   A healthy reconnect only reads the subscription list. A
   `live.Update.Migrated` retains its subscriptions. After a gap or
   overflow, refresh any application state that depends on missed events.
   Handle revocations explicitly and obtain any required grants before
   resuming.
5. Check `gateway.accept(&p, &msg)` before invoking chat handlers. It
   drops self echoes, channels outside the plan and messages forwarded by
   Shared Chat. Setting `allow_self = true` only changes the echo check.
   Check the receiving broadcaster with `gateway.allowed` for other
   events. Drain actions with `gateway.send(&mut api, &p, &action)`,
   which fixes the sender, checks the destination and sets
   `for_source_only` on every send. Inspect `is_sent` and `drop_reason`.
   The caller schedules sends and observes Twitch's chat rate limits.

The gateway scans up to 64 pages and 512 distinct subscriptions on the
saved conduit, with 64 KiB of JSON and 4,096 nodes per page. It finishes
the scan before changing subscriptions. A creation conflict triggers
one fresh scan and succeeds only when the exact subscription is now
enabled on this conduit.

## Shutdown and removal

Cancel the listener and close the guard for a normal shutdown. The next
run can resume the same conduit. For permanent removal, stop the reader
and call `(await gateway.stop(client, &p, path))?` while holding the lock.
It removes subscriptions and the saved conduit, then unlinks the state
file. A failed cleanup leaves the state file for a retry.

Treat the state file as an ownership record. If it is lost, the gateway
cannot identify the old conduit. It never adopts another conduit on the
strength of a matching app ID or shard count alone. After a crash during
the initial create, inspect the app's conduits before retrying if capacity
is limited.

See the [offline lifecycle tests](tests/gateway.gyr) and
[Twitch's EventSub management guide](https://dev.twitch.tv/docs/eventsub/manage-subscriptions/).
