// mote: check --programs --target rp2040
// An input program (docs/program.md §15): lower.mt's sampler takes din
// on each rising edge of clk and pushes a byte to the CPU every 8 bits.
// clk is not its input group (din is, which push reads), so its waits
// are WAIT GPIO words that load() gives clk's pin: GPIO4. main pops two
// bytes and drives a pin high through the SIO for each that is what
// test/sim/pio/timing.sh clocks in: GPIO8 for 0xa5, GPIO9 for 0x3c.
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

fn main() -> never {
    let s = sampler.load(clk = GPIO4, din = GPIO5).start()
    IO_BANK0_GPIO8_CTRL.funcsel = 5
    IO_BANK0_GPIO9_CTRL.funcsel = 5
    SIO_GPIO_OE_SET = 3 << 8
    let first = s.rx.pop().block()
    if first == 0xa5 {
        SIO_GPIO_OUT_SET = 1 << 8
    }
    let second = s.rx.pop().block()
    if second == 0x3c {
        SIO_GPIO_OUT_SET = 1 << 9
    }
    loop {}
}
