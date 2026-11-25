// os.clock: the host's clocks (docs/os.md §5). The monotonic clock never
// goes back and counts from an arbitrary start (the executor's clock and
// Instant are it); the realtime clock is the wall clock, in nanoseconds
// since 1970-01-01 UTC, which an administrator may set back.

use os.sys

// Nanoseconds of the monotonic clock.
pub fn monotonic_ns() -> u64 { sys.clock_ns(sys.CLOCK_MONOTONIC) }

// Microseconds of the monotonic clock.
pub fn monotonic_us() -> u64 { monotonic_ns() / 1000 }

// Nanoseconds since the epoch, by the wall clock.
pub fn realtime_ns() -> u64 { sys.clock_ns(sys.CLOCK_REALTIME) }

// A point of the monotonic clock.
pub struct Instant {
    ns: u64,
}

pub fn now() -> Instant { Instant { ns: monotonic_ns() } }

// The time since i.
pub fn elapsed(i: &Instant) -> Duration { (monotonic_ns() - i.ns).ns() }

// The time from a to b (b not before a).
pub fn between(a: &Instant, b: &Instant) -> Duration { (b.ns - a.ns).ns() }

// The process sleeps for d, the whole thread with it: in a task, await
// hal.timer.after(d) instead, which lets the other tasks run.
pub fn sleep(d: Duration) { sys.sleep_ns(d / 1.ns()) }

// The CPU time the process has used, user and system together.
pub fn cpu_time() -> Duration { (sys.cpu_time_us() * 1000).ns() }
