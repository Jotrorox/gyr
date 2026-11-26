// mote: check
// os.clock (docs/os.md §6): the monotonic clock never goes back, a sleep
// of 20 ms is at least that, the wall clock is past 2024, and the CPU
// time of a sleep is far below it. Run by ../../run.sh through `mote test`.
use os.clock

#[test]
fn the_monotonic_clock_never_goes_back() {
    var last = clock.monotonic_ns()
    var i: u32 = 0
    while i < 10000 {
        let t = clock.monotonic_ns()
        assert(t >= last)
        last = t
        i += 1
    }
}

#[test]
fn a_sleep_takes_its_time() {
    let t = clock.now()
    let c = clock.cpu_time()
    clock.sleep(20.ms())
    let wall = clock.elapsed(&t)
    assert(wall >= 20.ms() && wall < 2.s())
    assert(clock.cpu_time() - c < 10.ms())
}

#[test]
fn the_wall_clock_is_past_2024() {
    assert(clock.realtime_ns() / 1_000_000_000 > 1_704_067_200)
}

#[test]
fn civil_dates() {
    let e = clock.civil(0)
    assert(e.year == 1970 && e.month == 1 && e.day == 1 && e.hour == 0)
    let l = clock.civil(1_709_164_800 * 1_000_000_000 + 5)   // 2024-02-29
    assert(l.year == 2024 && l.month == 2 && l.day == 29 && l.nanos == 5)
    let n = clock.civil(1_735_689_599 * 1_000_000_000)      // 2024-12-31 23:59:59
    assert(n.year == 2024 && n.month == 12 && n.day == 31 && n.hour == 23 && n.minute == 59 && n.second == 59)
    assert(clock.wall().year >= 2025)
}

#[test]
fn instants_in_order() {
    let a = clock.now()
    clock.sleep(2.ms())
    let b = clock.now()
    assert(clock.between(&a, &b) >= 2.ms())
}
