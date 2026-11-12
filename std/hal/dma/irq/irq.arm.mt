// The DMA's first interrupt, DMA_IRQ_0, for hal.dma's waits (docs/dma.md
// §4): a channel that finishes raises its bit of INTR; with its bit of
// INTE0 on that interrupts, and this handler turns the channel's INTE0 bit
// off (INTR stays set, which is how the waiting task tells that its
// channel is done) and wakes it: on the full executor its waker slot alone
// (DONE[n], docs/exec.md §14.5), on the micro executor every task. This
// module binds DMA_IRQ_0 only when a program claims a DMA buffer.

use exec.event

// The full executor's waker slot of each channel.
pub static DONE: [Atomic<u8>; DMA_CHANNELS] = [Atomic.new(0); DMA_CHANNELS]

#[isr(DMA_IRQ_0)]
fn finished() {
    let s = DMA_INTS0 as u32
    DMA_INTE0 = DMA_INTE0 as u32 & ~s
    if event.exec_full() {
        var k: u8 = 0
        while k < DMA_CHANNELS {
            if (s >> k) & 1 != 0 { event.fire(&DONE[k]) }
            k += 1
        }
    } else {
        event.wake()
    }
}

// What makes a program use this module, and so bind the handler above:
// hal.dma's buffer claims call it. It does nothing else.
pub fn wanted() {}
