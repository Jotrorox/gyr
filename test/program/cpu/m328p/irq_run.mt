// mote: size
// test/program/pio/irq_cpu.mt's body on the cpu engine, as a burst: `wait
// irq 0` stalls the routine until main's irq_set raises flag 0, `irq wait
// 1` until its irq_clear clears flag 1 (docs/program.md §17.4).
// compare.sh checks its six highs against the PIO's.
program pulse {
    clock 1.mhz()
    out p: 1 pin
    loop {
        wait irq 0      // until the CPU raises flag 0 (irq_set)
        p = 1
        wait 4          // high 5 cycles: 5 us
        p = 0
        irq wait 1      // raises flag 1, until the CPU clears it (irq_clear)
        p = 1
        wait 9          // high 10 cycles: 10 us
        p = 0
    }
}

fn main() -> never {
    let h = pulse.load(p = PB0).start()
    var i: u8 = 0
    while i < 3 {
        h.irq_set(0)
        100.us().spin()
        h.irq_clear(1)
        100.us().spin()
        i += 1
    }
    loop {}
}
