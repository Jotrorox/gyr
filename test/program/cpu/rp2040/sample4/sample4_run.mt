// mote: size
// cpu/m328p/sample4_run.mt's body on the cpu engine of the RP2040
// (mote.toml): GPIO_IN masked and shifted down by the group's first pin
// (docs/program.md §17.3); sample4_run.sim clocks in the same nibbles.
program sample4 {
    in clk: 1 pin
    in d: 4 pins                        // read as a number, its first pin bit 0
    out rx: u8 shift left 8
    loop {
        wait clk == 1
        rx.push(d)                      // four bits: two nibbles a byte, the first on top
        wait clk == 0
    }
}

use hal.gpio

fn main() -> never {
    let one = gpio.pin(GPIO10).output()
    let two = gpio.pin(GPIO11).output()
    let s = sample4.load(clk = GPIO2, d = GPIO3).start()
    if s.rx.pop().block() == 0xa5 {
        gpio.set_high(&one)
    }
    if s.rx.pop().block() == 0x3c {
        gpio.set_high(&two)
    }
    loop {}
}
