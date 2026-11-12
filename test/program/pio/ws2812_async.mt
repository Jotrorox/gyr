// mote: size --target rp2040 --exec micro
// The WS2812 body of ws2812_load.mt fed by async fn main on the micro
// executor (docs/program.md §14.2): sixteen 24-bit words awaited one after
// the other. The joined TX FIFO holds eight and the OSR a ninth, so from
// the tenth on each push finds the FIFO full, turns on TXNFULL for
// machine 0 in PIO0's IRQ0_INTE and suspends; the executor sleeps in WFI
// until the machine takes a word and PIO0_IRQ_0 wakes it (seven times).
// test/sim/pio/timing.sh runs it: asleep some 180 us longer than
// ws2812_spin.mt, which spins on try_push, and the GPIO16 timeline edge
// for edge that one's.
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

static IDLE: Atomic<bool> = Atomic.new(false)

const WORDS: [u32; 16] = [0xa5c30f00, 0x5a3c9600, 0xff000000, 0x00ff0000, 0x0000ff00, 0x81818100, 0x7e7e7e00, 0x12345600, 0xc0ffee00, 0x0badf000, 0x13579b00, 0x2468ac00, 0xdeadbe00, 0x11111100, 0xeeeeee00, 0x00000100]

async fn main() -> never {
    let strip = ws2812.load(data = GPIO16).start()
    var i: u32 = 0
    while i < 16 {
        await strip.tx.push(WORDS[i])
        i += 1
    }
    loop {
        await IDLE.wait()
    }
}
