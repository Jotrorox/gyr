// PIO0's first interrupt for the handle's waits (docs/program.md §14.2):
// push, pop and irq turn on their machine's bit in PIO0_IRQ0_INTE (TX
// not full, RX not empty, a flag) and wait on the executor's events. On
// the micro executor this handler turns every bit off again, since the
// sources are levels that would keep interrupting, and wakes the tasks,
// each of which tests its own FIFO or flag again (docs/exec.md §3.1). On
// the full executor it turns off only the sources that interrupted and
// wakes their waiters alone, registered in TXW, RXW and FLAGW
// (docs/exec.md §14.5). This module binds PIO0_IRQ_0 only when a
// program waits on a machine of block 0.

use exec.event

// The full executor's waker slots: machine k's TX-not-full and
// RX-not-empty, and flag k's.
pub static TXW: [Atomic<u8>; 4] = [Atomic.new(0); 4]
pub static RXW: [Atomic<u8>; 4] = [Atomic.new(0); 4]
pub static FLAGW: [Atomic<u8>; 4] = [Atomic.new(0); 4]

#[isr(PIO0_IRQ_0)]
fn woken() {
    if event.exec_full() {
        let s = PIO0_IRQ0_INTS as u32
        PIO0_IRQ0_INTE = PIO0_IRQ0_INTE as u32 & ~s
        var k: u8 = 0
        while k < 4 {
            if (s >> k) & 1 != 0 { event.fire(&RXW[k & 3]) }
            if (s >> (k + 4)) & 1 != 0 { event.fire(&TXW[k & 3]) }
            if (s >> (k + 8)) & 1 != 0 { event.fire(&FLAGW[k & 3]) }
            k += 1
        }
    } else {
        PIO0_IRQ0_INTE = 0
        event.wake()
    }
}

// A wait on block 0: the compiler calls hal.engines.pio's wanted0() before
// each push, pop or irq of a program placed there, which calls this; that
// is what makes a program use this module and so bind the handler above.
pub fn wanted() {}
