// The micro executor's clock on an ESP part (docs/manifest.md §24.6):
// SYSTIMER's comparator 0 every EXEC_TICK_US microseconds, in its period
// mode, which the manifest's exec_tick starts; the interrupt matrix routes
// the source SYSTIMER_TARGET0 to a CPU line (the startup's, for every
// source a program binds). Its handler acknowledges the comparator and
// records the tick; the tasks count their own waits down in the round
// that follows (timer.after). As tick.mt, it binds SYSTIMER_TARGET0 only
// when a program uses the module: timer.after calls wanted().

use exec.event

// One tick: the manifest's period.
pub const TICK: Duration = (EXEC_TICK_US as u64 * 1000).ns()

#[isr(SYSTIMER_TARGET0)]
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
