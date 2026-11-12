// hal.timer on the RP2040 and the RP2350 under mote test (docs/exec.md
// §13): after(d) with .block() starts the tick (the manifest's tick_start:
// TIMER's alarm 0 every EXEC_TICK_US) and waits d / TICK + 1 ticks, the
// first of which may come at once: at least d - 1 ms and at most d + 1 ms
// of TIMER's 1 µs count (the manifest's tick_us); delay(d) counts cycles
// of the configured clock.
use hal.timer
use hal.timer.tick

#[test]
fn tick_is_a_millisecond() {
    assert(tick.TICK == 1.ms())
}

#[test]
fn after_waits_for_ticks() {
    timer.after(1.ms()).block()       // starts the tick
    assert(tick_armed())
    let t0 = tick_us()
    timer.after(5.ms()).block()
    let dt = tick_us() -% t0
    assert(dt >= 5000 && dt <= 6100)
}

#[test]
fn delay_counts_cycles() {
    timer.after(1.ms()).block()
    let t0 = tick_us()
    timer.delay(300.us())
    let dt = tick_us() -% t0
    assert(dt >= 300 && dt <= 302)
}
