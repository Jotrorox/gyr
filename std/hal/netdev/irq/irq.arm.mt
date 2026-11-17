// The simulator's network device's interrupt for hal.netdev's recv
// (docs/sim_net.md §6): a frame waiting with rxie set raises it; the
// handler clears rxie, so the waiting frame does not interrupt again, and
// wakes the receiver; recv takes the frames and sets rxie again when the
// FIFO is empty. This module binds the handler only when a program uses
// it, through recv. On the RP2350 the line is SPARE_IRQ_5 (simnet.mt).

use exec.event

// The full executor's waker slot of the receiver (docs/exec.md §14.5).
pub static RX: Atomic<u8> = Atomic.new(0)

#[isr(SPARE_IRQ_5)]
fn received() {
    NET_CTRL = 0
    if event.exec_full() {
        event.fire(&RX)   // the receiver alone
    } else {
        event.wake()
    }
}

// A recv that may wait: calling it is what makes a program use this
// module and so bind the handler above. It does nothing else.
pub fn wanted() {}
