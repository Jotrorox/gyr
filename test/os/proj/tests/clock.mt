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
