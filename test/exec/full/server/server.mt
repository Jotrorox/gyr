// mote: size --tasks
// Fifty clients spawned from the pinned stack `clients`, each finishing
// after a pseudo-random time (an LCG seeded with 12345), so they free
// their instances in an order nobody chose; then fifty more, which reuse
// the freed instances, and one whose handle main awaits.
use fmt
use hal.{timer, uart}

static DONE: Atomic<u16> = Atomic.new(0)
static ORDER: Atomic<u32> = Atomic.new(0)

#[pool(dynamic, stack = clients)]
async fn client(id: u8, ms: u16) -> u8 {
    await timer.after((ms as u32).ms())
    // A checksum of the order they finish in: each finishing client
    // folds its id in.
    ORDER.store(ORDER.load() *% 31 +% id as u32)
    DONE.add(1)
    id
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    var x: u32 = 12345
    var spawned: u16 = 0
    var busy: u16 = 0
    var wave: u8 = 0
    while wave < 2 {
        var i: u8 = 0
        while i < 50 {
            x = x *% 1103515245 +% 12345
            let ms = ((x >> 16) % 200 + 1) as u16
            match spawn client(i, ms) {
                Ok(_) => { spawned += 1 }
                Err(_) => { busy += 1 }
            }
            i += 1
        }
        log.info("wave {}: spawned {} busy {}", wave, spawned, busy)
        while DONE.load() != spawned {
            await timer.after(10.ms())
        }
        log.info("wave {}: {} done, order {}", wave, DONE.load(), ORDER.load())
        wave += 1
    }
    match spawn client(99, 5) {
        Ok(h) => log.info("joined {}", await h),
        Err(_) => log.info("busy"),
    }
    loop {
        await timer.after(1.s())
    }
}
