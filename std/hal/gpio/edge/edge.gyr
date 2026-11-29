// pin.edge on the micro executor (docs/exec.md §5): PCINT0's handler
// records a change of a pin enabled in the pin change mask in the
// executor's event byte, and the waiting task sees it in the next round.
// On the full executor it wakes the task registered in EDGE, the port's
// waker slot (docs/exec.md §14.5): PCINT0 does not say which pin changed.
// This module binds PCINT0 only when a program uses it (docs/passes.md
// §2): through pin.edge, which calls wanted().

use exec.event

pub static EDGE: Atomic<u8> = Atomic.new(0)

#[isr(PCINT0)]
fn changed() {
    if event.exec_full() {
        event.fire(&EDGE)
    } else {
        GPIOR1.b1 = 1
    }
}

// A wait on a pin change: calling it is what makes a program use this module
// and so bind the handler above. It does nothing else.
pub fn wanted() {}
