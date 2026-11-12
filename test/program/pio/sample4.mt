// mote: size --target rp2350
// cpu/m328p/sample4_run.mt's body on PIO: `wait 1 gpio` on the clock and
// `in pins, 4` from GPIO3..6 (docs/program.md §11.1); sample4.run.sim
// clocks in the same nibbles.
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
