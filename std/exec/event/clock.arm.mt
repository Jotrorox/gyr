// The full executor's clock on a Cortex-M part (docs/exec.md §14.4):
// the manifest's 1 µs count (TIMER's on the RP2 parts) is the tick, and
// one of its alarms is armed for the timer queue's head (the manifest's
// exec_now, exec_alarm, exec_clock; hal.timer.tick's handler acknowledges
// it with exec_alarm_ack). Between deadlines nothing interrupts the core.

// The ticks a wait of d counts: d in microseconds, plus one (the count
// may be about to step).
pub fn ticks_of(d: Duration) -> u64 { d / 1.us() + 1 }

pub fn now() -> u32 { exec_now() }

// The alarm at tick at; at once when at has come already (the part's
// alarm matches the count's low word only when it passes it).
pub fn alarm(at: u32) {
    exec_alarm(at)
    if due(at) {
        alarm_fired()
    }
}

// The highest priority executor's NVIC priority: what event.lock() masks
// to (docs/exec.md §15.4).
pub fn exec_ceiling() -> u8 { EXECUTORS[0].priority }
