# Timed chat messages

A `twitch.scheduler.Scheduler` holds up to 32 messages and owns each channel
ID and message body. Give it monotonic milliseconds from
`scheduler.now_ms()` or a deterministic test clock. Each successful
registration returns a unique ID for that scheduler.

```gyr
use std.str
use twitch.bot
use twitch.scheduler

#[test]
fn reminder() {
    var q = scheduler.new()
    var b = bot.new("bot")
    let id = scheduler.schedule(&mut q, 0, 1000, "channel", "Poll is open", every_ms = 60000).unwrap()
    assert(scheduler.next_deadline(&q).unwrap() == 1000)
    assert(scheduler.enqueue_due(&mut q, &mut b, 1000).unwrap().unwrap() == id)
    assert(str.eq(&bot.pop(&mut b).unwrap().text, "Poll is open"))
    assert(scheduler.cancel(&mut q, id))
}
```

Omit `every_ms` for one delivery. The delay and repeat period are in
milliseconds. Jobs fire in deadline order, using the registration order for
ties. A late recurring job runs once and advances to the next future tick
on the original schedule. For example, a reminder due at 10, 20 and 30
seconds, polled at 27 seconds, fires once and stays due next at 30 seconds.

Use `next_deadline` to set the next wake-up in your event loop. Recheck
after registration and cancellation. Call `enqueue_due` to move one ready
job into the [bot queue](bot.md). It returns `Ok(None)` when nothing is due.
On `Error.QueueFull`, drain the bot queue before retrying. The job remains
scheduled. Cancellation affects future occurrences only.

For a custom sender, `pop(&mut q, now)` consumes one due job and returns its
original deadline and owned `action`. The caller takes responsibility for
delivery and rate limits. `pending` counts all registered jobs. Regressing
timestamps fail with `Error.Invalid`, and an unrepresentable first deadline
fails with `Error.Limit`. The final representable recurrence is removed
after delivery. See the [clock and queue tests](tests/scheduler.gyr).
