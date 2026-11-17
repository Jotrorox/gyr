// The full executor's clock on an ESP part (docs/exec.md §14.4,
// docs/manifest.md §24.6): clock.arm.mt's, on the manifest's 1 µs count
// (SYSTIMER's unit 0 on the ESP32-C3, sixteen of its 16 MHz ticks a
// microsecond) with its comparator 0 as the alarm (exec_now, exec_alarm,
// exec_clock; hal.timer.tick's handler acknowledges it with
// exec_alarm_ack). Between deadlines nothing interrupts the core.

// The ticks a wait of d counts: d in microseconds, plus one (the count
// may be about to step).
pub fn ticks_of(d: Duration) -> u64 { d / 1.us() + 1 }

pub fn now() -> u32 { exec_now() }

// The alarm at tick at; at once when at has come already.
pub fn alarm(at: u32) {
    exec_alarm(at)
    if due(at) {
        alarm_fired()
    }
}

// An ESP part has one executor level: the priority executors' software
// interrupts (EXECUTORS, docs/manifest.md §21) are a Cortex-M part's, so
// event.lock() masks every interrupt.
pub fn exec_ceiling() -> u8 { 0 }
