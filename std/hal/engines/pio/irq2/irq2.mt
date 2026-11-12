// PIO2's first interrupt for the handle's waits (docs/program.md §14.2,
// §14.5): irq0's, for the RP2350's third block, whose registers the
// runtime reaches through the manifest's pio2_* hooks. This module binds
// PIO2_IRQ_0 only when a program waits on a machine of block 2.

use exec.event

pub static TXW: [Atomic<u8>; 4] = [Atomic.new(0); 4]
pub static RXW: [Atomic<u8>; 4] = [Atomic.new(0); 4]
pub static FLAGW: [Atomic<u8>; 4] = [Atomic.new(0); 4]

#[isr(PIO2_IRQ_0)]
fn woken() {
    if event.exec_full() {
        let s = pio2_ints()
        pio2_set_inte(pio2_inte() & ~s)
        var k: u8 = 0
        while k < 4 {
            if (s >> k) & 1 != 0 { event.fire(&RXW[k & 3]) }
            if (s >> (k + 4)) & 1 != 0 { event.fire(&TXW[k & 3]) }
            if (s >> (k + 8)) & 1 != 0 { event.fire(&FLAGW[k & 3]) }
            k += 1
        }
    } else {
        pio2_set_inte(0)
        event.wake()
    }
}

// A wait on block 2: the compiler calls hal.engines.pio's wanted2() before
// each push, pop or irq of a program placed there, which calls this.
pub fn wanted() {}
