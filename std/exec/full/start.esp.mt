// The full executor's set-up on an ESP part (docs/exec.md §14.4,
// docs/manifest.md §24.6): start.arm.mt's, on SYSTIMER's comparator 0: the
// manifest's exec_clock (the count running, the alarm's interrupt on) when
// a task can wait for time (the alarm's handler is bound).

use exec.event
use hal.cpu

fn clock_start() {
    if event.prio() {
        event.levels_start()   // the priority executors' interrupts (docs/exec.md §15.2)
    }
    if cpu.bound(SYSTIMER_TARGET0.vector) { exec_clock() }
}

// The timer queue, once a round, only where a task can wait for time
// (the alarm's handler is bound): otherwise none of it is linked. With
// priority executors the highest one expires it (exec.full's run_high,
// run_mid; docs/exec.md §15.3).
fn timer_queue() {
    if event.prio() {} else {
        if cpu.bound(SYSTIMER_TARGET0.vector) {
            if event.take_fired() { event.expire() }
        }
    }
}

// The timer queue in the highest priority executor, which the alarm's
// handler pends (event.alarm_fired).
fn timer_queue_top() {
    if cpu.bound(SYSTIMER_TARGET0.vector) {
        if event.take_fired() {
            let s = event.lock()
            event.expire()
            event.unlock(s)
        }
    }
}

// Nothing ready, interrupts masked: asleep until an interrupt, unless the
// alarm went off since the queue was looked at (with no clock, no alarm).
fn idle() {
    if cpu.bound(SYSTIMER_TARGET0.vector) {
        if event.fired_pending() {
            cpu.sei()
            return
        }
    }
    cpu.cpu_sleep(true)
}
