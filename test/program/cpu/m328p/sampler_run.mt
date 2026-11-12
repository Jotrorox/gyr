// mote: size
// The sampler of sampler.mt loaded on PB0 (clk) and PB1 (din), popped
// twice by main, which drives PB2 high for a first byte of 0xa5 and PB3
// for a second of 0x3c; compare.sh clocks the bytes in from a script.
program sampler {
    in clk: 1 pin
    in din: 1 pin
    out rx: u8 shift left 8
    loop {
        wait clk == 1
        rx.push(din)
        wait clk == 0
    }
}

use hal.gpio

fn main() -> never {
    let one = gpio.pin(PB2).output()
    let two = gpio.pin(PB3).output()
    let s = sampler.load(clk = PB0, din = PB1).start()
    if s.rx.pop().block() == 0xa5 {
        gpio.set_high(&one)
    }
    if s.rx.pop().block() == 0x3c {
        gpio.set_high(&two)
    }
    loop {}
}
