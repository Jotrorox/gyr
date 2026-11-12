// mote: check
// The handle's flags (docs/program.md §4): irq_set and irq_clear on a
// loaded or running program, with a constant 0 to 7 or any u8 value.
use hal.device.Pin

program pace {
    out led: 1 pin
    loop {
        wait irq 0
        led = 1
        irq wait 7
        led = 0
    }
}

#[claim(p)]
fn kick(p: Pin, n: u8) {
    let l = pace.load(led = p)
    l.irq_clear(7)
    let h = l.start()
    h.irq_set(0)
    h.irq_clear(n)
}
