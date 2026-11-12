// The priority executors (doc.pdf, "Concurrency": "#[executor(priority =
// high)] async fn motor() places that task on a second executor that the
// compiler creates inside the software interrupt the manifest names …
// Up to three levels"; docs/exec.md §15). Thread mode runs run() and the
// tasks of the low level; run_high and run_mid are the handlers of the
// manifest's EXECUTORS vectors (PendSV and a spare interrupt on the RP2
// parts), which the compiler binds when a task names their level. A wake
// of one of their tasks sets its bit in that executor's mask and pends
// its interrupt (async lowering's wake_bits), so the task runs as soon as
// nothing of a higher priority does: before thread mode, or a lower
// executor, goes on. Each polls its ready tasks until its mask is empty
// and returns; the highest also expires the timer queue, which the
// alarm's handler pends it for.

use exec.event

// Each core's program binds its own: PendSV and the spare interrupt are
// each core's, as its NVIC is (docs/cores.md §2).
pub const PER_CORE: bool = true

// The high executor: EXECUTORS[0]'s handler.
pub fn run_high() {
    let preempted = event.current()   // the waker of the task it interrupts
    if event.top() == 1 { timer_queue_top() }
    loop {
        let m = event.take_level(1)
        if m == 0 { break }
        event.poll_level(1, m)
    }
    event.set_current(preempted)
}

// The mid executor: EXECUTORS[1]'s handler.
pub fn run_mid() {
    let preempted = event.current()
    if event.top() == 2 { timer_queue_top() }
    loop {
        let m = event.take_level(2)
        if m == 0 { break }
        event.poll_level(2, m)
    }
    event.set_current(preempted)
}
