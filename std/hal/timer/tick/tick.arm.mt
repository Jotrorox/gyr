// The micro executor's clock on a Cortex-M part (docs/exec.md §13):
// TIMER's alarm 0 every EXEC_TICK_US microseconds of its 1 µs count (1 ms
// on the RP2040), which the manifest's exec_tick starts. Its handler
// acknowledges and re-arms the alarm and records the tick; the tasks count
// their own waits down in the round that follows (timer.after). As
// tick.mt, it binds TIMER_IRQ_0 only when a program uses the module:
// timer.after calls wanted().

use exec.event

// One tick: the manifest's period.
pub const TICK: Duration = (EXEC_TICK_US as u64 * 1000).ns()

#[isr(TIMER_IRQ_0)]
fn alarm() {
    if event.exec_full() {
        exec_alarm_ack()   // the full executor's alarm (docs/exec.md §14.4)
        event.alarm_fired()
    } else {
        exec_tick_ack()
        event.tick()
    }
}

// A wait on the tick: calling it is what makes a program use this module
// and so bind the handler above. It does nothing else.
pub fn wanted() {}
