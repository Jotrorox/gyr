// mote: build --target rp2040 -o /dev/null
// A static in eeprom memory (docs/thumb.md §10): the RP2040 has none, and
// the backend refuses it at the static.
// error@+1: a static in eeprom memory is not supported by the Thumb backend
static e: u8 in eeprom = 3
static var out: u8 = 0

fn main() -> never {
    out = e
    loop {}
}
