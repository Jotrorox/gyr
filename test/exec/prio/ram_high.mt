// mote: stack
// dma_high.mt with its high task #[ram] (docs/thumb.md §15, docs/stack.md
// §10.3): the task's poll runs from SRAM, so run_high, in flash, calls it
// far (push {r0} ... blx ip: four bytes more in the handler's frame), and
// the poll calls its runtime copies (__memcpy_ram, __umull_ram, the trap
// stubs' copies) near. mote stack's bound for the high executor counts
// the far call; ram_high.run.sim checks it, the profile's cycles and the
// SRAM code's misses (none) against mote stack and mote timing.
use hal.{dma, gpio, uart}
use hal.dma.mem

static var A: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
static var B: [u32; 8] = [0; 8]
static SPINS: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
#[ram]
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
