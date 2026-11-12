// mote: check --std ../../../std --target atmega328p
// hal.power drives the ATtiny85's MCUCR and its sleep modes, so it names
// its part (`use hal.devices.attiny85`); on the ATmega328P it is one error
// that names both parts, at the program's use, and nothing is resolved
// (docs/exec.md §7).
// error@+1: module hal.power is written for the attiny85 (it uses hal.devices.attiny85), and the program's device is the atmega328p
use hal.power

fn main() -> never {
    power.reset()
}
