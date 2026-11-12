// mote: size
// The nibbles of two words fed to PIO2 by DMA (docs/program.md §14.4,
// §14.5): dma_to on a program of block 2 is TXF0 at PIO2's base + 0x10,
// paced by DREQ 16, PIO2's first. cpu/compare.sh checks its sixteen values
// against block 0's run.
use hal.dma

program nibbles {
    clock 1.mhz()
    out bus: 4 pins
    in tx: u32 shift left 32
    loop {
        bus = tx.next(4)
        wait 4
    }
}

static var WORDS: [u32; 2] = [0x12345678, 0x9abcdef0]

static IDLE: Atomic<bool> = Atomic.new(false)

async fn main() -> never {
    let h = nibbles.load(bus = GPIO16).start()
    let ch = dma.channel(DMA0)
    let t = ch.start(dma.buffer32(&mut WORDS), h.tx.dma_to())
    let (words, ch) = await t.done()
    words.leak()
    ch.leak()
    loop {
        await IDLE.wait()
    }
}
