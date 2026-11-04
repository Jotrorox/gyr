// mote: check --target attiny85
// doc.pdf, "Interrupts and signals": on an ATtiny85 PCINT fires on any
// change, so pcint.enable(btn, edge = falling) is a compile error that
// suggests pcint.enable(btn) plus a level test (docs/manifest.md §9: the
// manifest's INTERRUPTS say PCINT0 senses `change` only, and #[sense] on
// hal.pcint.enable checks every call against it). pin.edge says the same.
use hal.{gpio, pcint}

async fn waits(btn: &gpio.Input) {
    // error@+1: PCINT0 on the attiny85 cannot detect a rising edge; it senses change, so use btn.edge() and test the pin's level where the change is handled
    await btn.edge(rising)
}

fn main() -> never {
    let btn = gpio.pin(PB2).input(pullup)
    // error@+1: PCINT0 on the attiny85 cannot detect a falling edge; it senses change, so use pcint.enable(btn) and test the pin's level where the change is handled
    pcint.enable(btn, edge = falling)
    pcint.enable(btn, edge = change)
    pcint.enable(btn)
    loop {}
}
