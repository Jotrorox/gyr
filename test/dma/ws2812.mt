// mote: size --target rp2040 --exec micro
// The WS2812 body of test/program/pio/ws2812_async.mt fed a frame of
// sixteen pixels by DMA (docs/dma.md §2, docs/program.md §14.4): the
// frame is a claimed static of sixteen words, already shifted as the
// stream wants them (24 bits at the top); DMA0 writes them to the
// machine's TX FIFO, paced by its DREQ (the FIFO not full), while main
// sleeps in WFI until DMA_IRQ_0. test/dma/run.sh checks GPIO16's timeline
// against ws2812_spin.mt's, edge for edge: the same 384 bits, no gap.
use hal.dma

program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in  tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}

static var FRAME: [u32; 16] = [0xa5c30f00, 0x5a3c9600, 0xff000000, 0x00ff0000, 0x0000ff00, 0x81818100, 0x7e7e7e00, 0x12345600, 0xc0ffee00, 0x0badf000, 0x13579b00, 0x2468ac00, 0xdeadbe00, 0x11111100, 0xeeeeee00, 0x00000100]

static IDLE: Atomic<bool> = Atomic.new(false)

async fn main() -> never {
    let strip = ws2812.load(data = GPIO16).start()
    let ch = dma.channel(DMA0)
    let t = ch.start(dma.buffer32(&mut FRAME), strip.tx.dma_to())
    let (frame, ch) = await t.done()
    frame.leak()
    ch.leak()
    loop {
        await IDLE.wait()
    }
}
