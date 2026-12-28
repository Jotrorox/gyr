# Chat and stream statistics

Keep one `analytics.Stats` per channel and pass each deduplicated event to
`analytics.record` once. The channel ID and command prefix are borrowed.
The accumulator copies chatter IDs and discards the original event.
A fresh `analytics.new` starts a new reporting period.

```gyr
use twitch.analytics
use twitch.mock

#[test]
fn chat_summary() {
    var s = analytics.new("room")
    var sim = mock.simulator("bot", "room")
    let m = mock.receive(&mut sim, "alice", "!ping").unwrap()
    analytics.message(&mut s, &m, 1000).unwrap()
    analytics.record(&mut s, &mock.raid(&mut sim, "other", 50).unwrap(), 1100).unwrap()
    let view = analytics.snapshot(&s, 1200).unwrap()
    assert(view.chatters == 1 && view.commands_last_minute == 1)
    assert(view.totals.raid_viewers == 50)
}
```

- Use `message` for a chat-only handler. A prefix followed immediately by
  a nonblank character counts as a command attempt, independently of
  permission checks and dispatch. The prefix defaults to `!`. An empty
  prefix disables command counting. Pass monotonic milliseconds to every
  operation, for example [scheduler.now_ms()](scheduler.md).
- `snapshot` reports cumulative totals and counts in the current second and
  preceding 59 seconds. `chatter(&s, user_id)` returns individual counts and
  the last observed message time. Up to 512 distinct user IDs of at most
  64 bytes fit. Extra messages increment `totals.untracked_messages` and
  still count toward totals and rates. In that case the chatter count is
  a lower bound and `top` ranks the tracked users. Ties favor first arrival.
- Feed `sample(&mut s, Some(viewer_count), now)` after a successful
  [Helix stream lookup](helix.md). Use `None` for an offline channel.
  Stream events also update live status. `observed_live_ms` measures live
  time since observation began across all sessions. Check Helix again
  after a delivery gap. The accumulator cannot reconstruct missed events.
- Gift totals come from gift events. Individual gift receipts, chat notices
  and redemption updates are skipped to avoid double counting. Keep
  `chat_bits` and `cheer_bits` separate because these sources can describe
  the same cheer. Counters saturate at the maximum unsigned 64-bit value.

See [analytics tests](tests/analytics.gyr) for time windows and overflow.
