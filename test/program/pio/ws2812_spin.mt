// mote: size --target rp2040 --exec micro
// ws2812_async.mt with its waits spun: async fn main offers each word by
// try_push until the FIFO takes it, so the core never sleeps while it
// feeds the machine. test/sim/pio/timing.sh compares the two GPIO16
// timelines edge for edge (docs/program.md §14.2).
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
        while !strip.tx.try_push(WORDS[i]) {}
        i += 1
    }
    loop {
        await IDLE.wait()
    }
}
