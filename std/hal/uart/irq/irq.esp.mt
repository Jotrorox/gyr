// UART0's receive interrupt for hal.uart's read on an ESP part
// (docs/manifest.md §24.6): a byte in the RX FIFO (rxfifo_full over a
// threshold of 0) turns the interrupt off at the block and clears it, so a
// full FIFO does not keep interrupting, and wakes the tasks; read takes the
// bytes and turns it on again when the FIFO is empty. The startup routes
// the source UART0 to a CPU line (docs/rv32.md §4.1); this module binds it
// only when a program uses it, through read.

use exec.event

// The full executor's waker slot of the receiver (docs/exec.md §14.5).
pub static RX: Atomic<u8> = Atomic.new(0)

#[isr(UART0)]
fn received() {
    UART0_INT_ENA = 0
    UART0_INT_CLR = 1
    if event.exec_full() {
        event.fire(&RX)   // the reader alone
    } else {
        event.wake()
    }
}

// A read that may wait: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
