# Hosted Twitch applications

Use an [app access token](auth.md) to create webhook and conduit subscriptions.
For events with a user scope, get the relevant user's consent for the same
client ID first. Keep each application's client, grants and callback secrets
separate. See [Twitch subscription authorization](https://dev.twitch.tv/docs/eventsub/manage-subscriptions/).

## Receive a webhook

Route POST requests for the public HTTPS callback on port 443 to a handler
like this one. Supply the original headers and body. A proxy that rewrites
the JSON will invalidate the signature. Generate a random secret for each
callback, such as 32 random bytes encoded in hex. Twitch accepts 10 to 100
ASCII characters. Use the same secret with
`eventsub.Destination.Webhook { callback, secret }` when
[creating the subscription](eventsub.md).

```gyr
use os.clock
use std.encoding.json
use std.fmt
use std.http
use std.stream.Stream
use twitch.common.Error
use twitch.events
use twitch.webhook

async fn callback<S: Stream>(s: &mut S, req: &http.Request, secret: &[u8], seen: &mut [webhook.Entry]) {
    var nodes: [json.Node; 2048] = [json.NODE; 2048]
    let delivery = match webhook.receive(&req.headers, req.body, secret, clock.timestamp(), seen, &mut nodes) {
        Ok(v) => v,
        Err(e) => {
            let code: u16 = match e {
                Error.Unauthorized => 403,
                Error.Busy => 503,
                _ => 400,
            }
            await http.respond(s, code, "", "")
            return
        }
    }
    match delivery {
        webhook.Delivery.Notification(n) => match events.decode(n.kind, n.event) {
            Ok(events.Event.Follow(f)) => fmt.println("Follow from {}", f.user_login),
            _ => {}
        },
        webhook.Delivery.Revocation(r) => fmt.println("{} revoked ({})", r.kind, r.status),
        _ => {}
    }
    await webhook.acknowledge(s, &delivery)
}
```

Keep one table such as `var seen: [webhook.Entry; 4096] = [webhook.EMPTY; 4096]`
across calls on a single executor. Size it for the peak number of distinct
deliveries in ten minutes plus clock skew. Each call checks the HMAC over the
message ID, timestamp and raw body with a constant-time comparison. It rejects
timestamps older than ten minutes or more than 30 seconds ahead of the host.
An authenticated retry returns `Delivery.Duplicate`. A full table returns
`Error.Busy` and preserves all live IDs. Challenge retries still get the raw
challenge, up to 1024 bytes. The helper sends HTTP 200 for a challenge and
204 for accepted notifications, revocations and duplicates.
See [Twitch webhook delivery](https://dev.twitch.tv/docs/eventsub/handling-webhook-events/)
and [replay protection](https://dev.twitch.tv/docs/eventsub/#guarding-against-replay-attacks).

The in-memory table records delivery before dispatch and disappears on
restart. For multiple processes or durable delivery, call
`webhook.verify(&req.headers, req.body, secret, now, &mut nodes)` instead.
It performs the same signature, timestamp and payload checks and leaves
duplicate detection to you. Store the returned `id` and enqueue the work
in one transaction, retaining the ID through `expires`. Acknowledge only
after committing. Keep retries idempotent and answer challenges promptly.
Both interfaces borrow header bytes, body bytes and parser nodes. Copy
anything needed after reusing them.

## Assign conduit shards

A conduit routes subscriptions across WebSocket sessions or webhook
callbacks. Create a conduit once with `conduits.create(c, count)`, persist
its ID, and use `conduits.list(c)` to reconcile on restart. Each shard
needs a destination.

Use `live.listen_shard(c, conduit_id, shard_number, &mut inbox)` with an
app token to run a WebSocket shard. As with [local subscriptions](README.md#build-an-application),
run the consumer concurrently. The listener validates the app token,
assigns the shard on welcome and checks Twitch's per-shard result before
emitting `Connected`. At that point create any missing subscriptions with
`eventsub.Destination.Conduit(conduit_id)` on a separate client. A fresh
connection reassigns the shard. Existing subscriptions remain attached
to the conduit across reconnections. Handle revocations in the consumer.
Stopping the listener leaves those subscriptions and the conduit in place.

To manage a WebSocket session yourself, call the following function within
ten seconds of receiving the session welcome.

```gyr
use std.encoding.json
use twitch.common.Error
use twitch.conduits
use twitch.eventsub
use twitch.transport

async fn assign(c: &mut transport.Client, id: &[u8], shard: u32, session: &[u8]) -> Result<(), Error> {
    let changes = [conduits.Assignment { id: shard, destination: eventsub.Destination.WebSocket(session) }]
    var body: [u8; 1024] = [0; 1024]
    var out: [u8; 4096] = [0; 4096]
    var nodes: [json.Node; 128] = [json.NODE; 128]
    let result = (await conduits.update_shards(c, id, &changes, &mut body, &mut out, &mut nodes))?
    if result.errors.len() != 0 { return Err(Error.Protocol) }
    Ok(())
}
```

- A batch can change up to 100 distinct shards. Number them from zero.
  For webhook destinations, protect the request buffer because it contains
  the secret. The callback above also answers shard verification challenges.
- HTTP 202 can include both successes and failures. Read
  `conduits.shard(&result, i)` for each item in `result.data` and
  `conduits.failure(&result, i)` for each item in `result.errors`.
  Inspect each status before assuming delivery is enabled.
- Call `conduits.shards(c, id, &mut out, &mut nodes, status = "enabled")`
  to query assignments. Omit the status to see all assigned shards.
  Pass `after = &page.cursor` while the cursor is nonempty. The cursor is
  owned. Other page views borrow `out` and `nodes`.
- Subscribe using `eventsub.Destination.Conduit(id)`. Reassign disabled
  shards as needed. Lowering the count with `conduits.resize` removes
  higher-numbered shards. Calling `conduits.delete` disables the associated
  subscriptions.

See the [Conduits API](https://dev.twitch.tv/docs/api/reference/conduits/),
[Twitch routing and recovery guide](https://dev.twitch.tv/docs/eventsub/handling-conduit-events/)
and [offline integration tests](tests/hosted.gyr).
