// The full executor's set-up on an AVR part (docs/exec.md §14.4), as the
// micro executor's (docs/exec.md §3): Timer0 with its overflow interrupt
// when a task can wait for time (the tick's handler is bound), and the
// sleep mode that keeps it running; the manifest's exec_tick and
// exec_sleep. Here and not in exec.event, which any program that waits
// loads: a part without those hooks still checks.

use exec.event
use hal.cpu

fn clock_start() {
    let tick = cpu.bound(TIMER0_OVF.vector)
    if tick { exec_tick() }
    exec_sleep(if tick { Mode.Idle } else { Mode.PowerDown })
}

// The timer queue, once a round, only where a task can wait for time
// (the tick's handler is bound): otherwise none of it is linked.
fn timer_queue() {
    if cpu.bound(TIMER0_OVF.vector) {
        if event.take_fired() { event.expire() }
    }
}

// Nothing ready, interrupts masked: asleep until an interrupt, unless the
// alarm went off since the queue was looked at (with no clock, no alarm).
fn idle() {
    if cpu.bound(TIMER0_OVF.vector) {
        if event.fired_pending() {
            cpu.sei()
            return
        }
    }
    cpu.cpu_sleep(true)
}

// The priority executors' share (docs/exec.md §15): an AVR part has none,
// and calls_check refuses #[executor(priority = …)] there.
fn timer_queue_top() {}
