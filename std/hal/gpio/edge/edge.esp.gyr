// pin.edge on an ESP part (docs/manifest.md §24.6, docs/exec.md §13): the
// GPIO source's handler acknowledges the pins that interrupted (their
// GPIO_STATUS bits, cleared through GPIO_STATUS_W1TC) and records a change
// in the executor's events, or on the full executor wakes each pin's
// waiter; the waiting task sees it in the next round. A level interrupt
// (Edge.Low) keeps interrupting while the pin is low, as on the other
// parts. The startup routes the source to a CPU line (docs/rv32.md §4.1);
// this module binds GPIO only when a program uses it, through pin.edge.

use exec.event

// The full executor's waker slot of each pin (docs/exec.md §14.5), indexed
// by the pin's number (32 of them, so `bit & 31` needs no bounds check).
pub static EDGES: [Atomic<u8>; 32] = [Atomic.new(0); 32]

#[isr(GPIO)]
fn changed() {
    let s = GPIO_STATUS as u32
    GPIO_STATUS_W1TC = s
    if event.exec_full() {
        var p: u8 = 0
        while p < 32 {
            if (s >> p) & 1 != 0 { event.fire(&EDGES[p & 31]) }
            p += 1
        }
        return
    }
    event.change()
}

// A wait on a pin change: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
