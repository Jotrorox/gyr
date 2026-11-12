// mote: check
// A body that never waits for the CPU (no stream, no irq wait, no wait on
// a pin) would hold the core for ever with interrupts masked: the cpu
// engine refuses it (docs/program.md §17.4).
program blink {
    out led: 1 pin
    loop { led = 1; wait 3; led = 0; wait 3 } // error@+0: program 'blink' would hold the CPU for ever on the cpu engine: this loop never waits for the CPU (a stream's next() or push(), irq wait N or wait irq N), and the engine runs a body with interrupts masked from one such wait to the next
}

fn main() -> never {
    let b = blink.load(led = PB0).start()
    loop {}
}
