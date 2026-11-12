// mote: check
// A program has flags 0 to 7 (`irq N` in its body, docs/program.md §7.5),
// and the handle's irq, irq_set and irq_clear take one of them.
use hal.device.Pin

program pace {
    out led: 1 pin
    loop {
        wait irq 0
        led = 1
        led = 0
    }
}

fn kick(p: Pin) {
    let h = pace.load(led = p).start()
    h.irq_set(8) // error@+0: a program has flags 0 to 7 (irq N in its body), not 8
}
