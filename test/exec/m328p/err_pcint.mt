// mote: check --std ../../../std --target atmega328p
// hal.pcint drives the ATtiny85's GIMSK and PCMSK, so it names its part
// (`use hal.devices.attiny85`); on the ATmega328P it is one error that
// names both parts, at the program's use, and nothing is resolved
// (docs/exec.md §7).
// error@+1: module hal.pcint is written for the attiny85 (it uses hal.devices.attiny85), and the program's device is the atmega328p
use hal.{gpio, pcint}

fn main() -> never {
    let btn = gpio.pin(PB0).input(pullup)
    pcint.enable(btn)
    loop {}
}
