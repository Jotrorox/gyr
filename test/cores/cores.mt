// mote: check --cores
// The statics rule's dump (docs/cores.md §7): each program, then every
// static some program reaches (the standard library's own only when two
// do), its kind, the programs, and for a shared Spsc its ends and form.
use hal.gpio
use sync.Spsc

static var TICKS: u32 = 0
static NAMES: [u8; 3] = [1, 2, 3]
static up: shared Spsc<u32, 8> = Spsc.new()
static down: shared Spsc<[u8; 16], 4> in sram = Spsc.new()

core 1 {
    var k: u32 = 0
    loop {
        let b = down.pop().block()
        k = k +% b[0] as u32 +% NAMES[0] as u32
        _ = up.try_push(k)
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        _ = down.try_push([NAMES[1]; 16])
        let v = await up.pop()
        TICKS +%= v
        led.toggle()
    }
}
