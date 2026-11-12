// mote: check --programs
// An input body on the cpu engine (test/program/pio/sampler.mt's): each
// wait on a pin is polled, and returns to the CPU while it does not hold;
// the bit is read at its cycle after the edge (docs/program.md §17.4).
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
