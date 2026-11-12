// mote: check --std ../../../std --target atmega328p
// hal.pcint on the ATmega328P: the pins of port B raise PCINT0 through
// PCMSK0 and PCICR, which the manifest's pcint_on and pcint_off write
// (docs/exec.md §7).
use hal.{gpio, pcint}

fn main() -> never {
    let btn = gpio.pin(PB0).input(pullup)
    pcint.enable(btn)
    loop {}
}
