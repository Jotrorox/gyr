// mote: size --target rp2350
// A flag raised and cleared from the CPU (docs/program.md §4): the body
// waits for flag 0, which main raises with irq_set, pulses 5 us, raises
// flag 1 and waits until main clears it with irq_clear, then pulses 10
// us; three times, 100 us apart. On PIO irq_set is a write to IRQ_FORCE
// and irq_clear one to IRQ. cpu/compare.sh runs it beside the cpu
// engine's runs of the same body (cpu/m328p/irq_run.mt, cpu/rp2040/ and
// cpu/rp2350/irq_run.mt): six highs of 5 and 10 us on each.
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
    let h = pulse.load(p = GPIO16).start()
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
