// mote: build --sim --target attiny85 --asm
// The simulator models no EEPROM and the backend does not read it yet
// (docs/avr.md §10): a static in eeprom is refused.
// error@+1: a static in eeprom memory is not supported by the AVR backend
static var calib: u8 in eeprom = 5

fn main() -> u8 { calib }
