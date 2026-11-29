// UART0's receive interrupt for hal.uart's read on the micro executor
// (docs/exec.md §13): a byte (or the receive timeout) turns the
// interrupts off, so a full FIFO does not keep interrupting, and wakes the
// tasks; read takes the bytes and turns them on again when the FIFO is
// empty. This module binds UART0_IRQ only when a program uses it, through
// read. It is a Cortex-M part's only: on AVR the module has no file.

use exec.event

// The full executor's waker slot of the receiver (docs/exec.md §14.5).
pub static RX: Atomic<u8> = Atomic.new(0)

#[isr(UART0_IRQ)]
fn received() {
    UART0_IMSC = 0
    if event.exec_full() {
        event.fire(&RX)   // the reader alone
    } else {
        event.wake()
    }
}

// A read that may wait: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
