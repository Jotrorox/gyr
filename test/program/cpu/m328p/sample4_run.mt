// mote: size
// A group of four pins read (docs/program.md §17.3): sample4 pushes the
// level of PB1..PB4 as a number at each rising edge of PB0, and main pops
// two bytes, driving PB5 high for 0xa5 and PB6 for 0x3c. sample4_run.sim
// clocks in the nibbles a, 5, 3, c; pio/sample4.mt is the same body on
// PIO (`in pins, 4`) and cpu/rp2350/sample4/ on the RP2350's cpu engine.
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
    let one = gpio.pin(PB5).output()
    let two = gpio.pin(PB6).output()
    let s = sample4.load(clk = PB0, d = PB1).start()
    if s.rx.pop().block() == 0xa5 {
        gpio.set_high(&one)
    }
    if s.rx.pop().block() == 0x3c {
        gpio.set_high(&two)
    }
    loop {}
}
