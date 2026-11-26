// The full executor on a host (docs/exec.md §16): no interrupt ends its
// sleep, so the sleep is a wait in the host's wake source (os.wake:
// kqueue on macOS, io_uring or epoll on Linux) with the timer queue's
// next deadline as its timeout. When no task is ready, no deadline is queued and no
// descriptor is armed, nothing can make a task ready again: the process
// ends, with status 0 (the simulator's "stop sleep" on a part) — unless
// the program handles a signal, whose handler may (docs/os.md §10).

use exec.event
use hal.host
use os.wake

fn clock_start() { wake.start() }

// The timer queue, once a round: the armed deadline that has come raises
// the alarm, which expires the queue.
fn timer_queue() {
    event.alarm_due()
    if event.take_fired() { event.expire() }
}

// Nothing ready: blocked in the wake source until a descriptor is ready
// or the deadline comes.
fn idle() {
    if event.fired_pending() {
        return
    }
    let t = event.alarm_wait_us()
    if t == 0 {
        return   // the deadline has come: the next round raises it
    }
    if t < 0 && !wake.armed() && host.HANDLED == 0 {
        host.exit(0)
    }
    wake.wait(t)
}

// The priority executors' share (docs/exec.md §15): a host has none, and
// calls_check refuses #[executor(priority = …)] there.
fn timer_queue_top() {}
