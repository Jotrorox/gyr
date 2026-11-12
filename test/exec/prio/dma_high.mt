// mote: size --events
// A high task that waits for DMA (docs/exec.md §15.3, docs/dma.md §6):
// DMA_IRQ_0's handler fires the channel's waker slot, hal.dma.irq.DONE,
// and the wake is routed by the waker alone, so it pends the high
// executor while thread mode's task spins and never awaits. The high task
// copies eight words by DMA and sends their checksum (0xcc) over the UART,
// whose TX interrupt wakes it the same way; on thread mode's executor it
// would never run again (dma_high.run.sim). The events dump shows the
// slots and the executor of each waiter.
use hal.{dma, gpio, uart}
use hal.dma.mem

static var A: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
static var B: [u32; 8] = [0; 8]
static SPINS: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
async fn fast(led: gpio.Output) {
    var l = led
    var tx = uart.tx(GPIO0, baud = 115200)
    let c = mem.copy(dma.channel(DMA2), dma.buffer32(&mut A), dma.buffer32(&mut B))
    let (a, b, ch) = await c.done()
    var s: u32 = 0
    var i: u32 = 0
    while i < 8 {
        s += b.get(i) * (i + 1)
        i += 1
    }
    await tx.write(s as u8)
    l.toggle()
    a.leak()
    b.leak()
    ch.leak()
    tx.leak()
    l.leak()
}

// A busy computation: it never gives thread mode's executor back.
async fn crunch() -> never {
    loop {
        SPINS.add(1)
    }
}

async fn main() {
    spawn fast(gpio.pin(GPIO25).output())
    spawn crunch()
}
