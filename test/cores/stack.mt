// mote: stack
// mote stack with core blocks (docs/cores.md §8): main's path and each
// other core's from its entry part (__core1, which calls the block), then
// one line per core against its own stack: core 0's from its top down to
// core 1's, core 1's down to the statics.
use hal.gpio
use sync.Spsc

static q: shared Spsc<[u32; 8], 2> = Spsc.new()

fn sum(xs: &[u32; 8]) -> u32 {
    var s: u32 = 0
    var i: usize = 0
    while i < 8 {
        s = s +% xs[i]
        i += 1
    }
    s
}

core 1 {
    let led = gpio.pin(GPIO2).output()
    loop {
        let xs = q.pop().block()
        if sum(&xs) & 1 == 1 {
            led.toggle()
        }
    }
}

fn main() -> never {
    var n: u32 = 0
    loop {
        _ = q.try_push([n; 8])
        n +%= 1
    }
}
