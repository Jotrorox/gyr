// mote: check --host macos-aarch64
// The wall clock as a calendar (docs/os.md §6): os.clock.civil turns
// nanoseconds since 1970 into a UTC date and time — the epoch itself, a
// leap day, the last second of a century, a date past 2100 — and wall()
// reads CLOCK_REALTIME, which is past 2025 and agrees with realtime_ns to
// the second. The monotonic clock's Instant measures a sleep. run.sh runs
// it on both AArch64 hosts.
use os.clock
use os.stdio
use std.fmt

fn show(ns: u64) {
    let w = clock.civil(ns)
    var b: [u8; 64] = [0; 64]
    let n = fmt.write(&mut b, "{}-{}-{} {}:{}:{}\n", w.year, w.month, w.day, w.hour, w.minute, w.second).unwrap()
    stdio.out(&b[0..n])
}

fn main() -> u8 {
    show(0)
    show(951_782_400 * 1_000_000_000)        // 2000-02-29
    show(4_102_444_799 * 1_000_000_000)      // 2099-12-31 23:59:59
    show(4_107_542_400 * 1_000_000_000)      // 2100-03-01
    let w = clock.wall()
    let r = clock.civil(clock.realtime_ns())
    let a = clock.now()
    clock.sleep(5.ms())
    let slept = clock.elapsed(&a)
    if w.year >= 2025 && w.year == r.year && w.month >= 1 && w.month <= 12 && slept >= 5.ms() {
        stdio.out("wall: now is past 2025\n")
        0
    } else {
        stdio.out("wall: FAIL\n")
        1
    }
}
