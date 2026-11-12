// mote: debug --dump --target rp2350
// The line table of a small program (docs/debug.md §10): main, a function
// called from two places (so it stays a call) and gpio's functions inlined
// into main from std/hal/gpio, whose rows name gpio's file. Every
// function's rows ascend, cover its code exactly once (the literal pools
// left out) and name the lines that have code; the check says so. The
// statics make a .data (loaded from flash), a .bss and a .rodata.
use hal.{gpio, timer}

static var presses: u32 = 7
static var seen: u32 = 0
static STEPS: [u8; 4] in flash = [1, 2, 4, 8]

fn weight(x: u32, n: u32) -> u32 {
    var acc: u32 = 0
    var i: u32 = 0
    while i < n {
        acc = acc +% (x >> i)
        i += 1
    }
    acc
}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    let btn = gpio.pin(GPIO2).input(pullup)
    var n: u32 = 1
    loop {
        if btn.is_low() {
            n = weight(n, 3) +% 1
            presses += 1
            timer.delay(20.ms())
        }
        seen = n
        if weight(n, STEPS[(n & 3) as usize] as u32) & 1 == 1 {
            led.toggle()
        }
    }
}
