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

// A moment of the wall clock in UTC, as a calendar writes it.
pub struct WallTime {
    pub year: u16,
    pub month: u8,     // 1..12
    pub day: u8,       // 1..31
    pub hour: u8,
    pub minute: u8,
    pub second: u8,
    pub nanos: u32,
}

// Now, by the wall clock (CLOCK_REALTIME), in UTC.
pub fn wall() -> WallTime { civil(realtime_ns()) }

// ns nanoseconds after 1970-01-01 00:00:00 UTC as a calendar date and time
// (the proleptic Gregorian calendar; leap seconds are not counted, as the
// OS does not count them).
pub fn civil(ns: u64) -> WallTime {
    let secs = ns / 1_000_000_000
    let days = secs / 86400
    let rem = secs % 86400
    // days since 0000-03-01, in 400-year eras of 146097 days
    let z = days + 719468
    let era = z / 146097
    let doe = z - era * 146097
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100)
    let mp = (5 * doy + 2) / 153
    let d = doy - (153 * mp + 2) / 5 + 1
    let m = if mp < 10 { mp + 3 } else { mp - 9 }
    let y = yoe + era * 400 + if m <= 2 { 1 } else { 0 }
    WallTime {
        year: y as u16,
        month: m as u8,
        day: d as u8,
        hour: (rem / 3600) as u8,
        minute: (rem / 60 % 60) as u8,
        second: (rem % 60) as u8,
        nanos: (ns % 1_000_000_000) as u32,
    }
}
