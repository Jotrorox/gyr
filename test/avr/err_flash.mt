// mote: build --sim --target attiny85 --asm
// The image must fit the flash (docs/avr.md §2): a 9000-byte table does
// not fit the ATtiny85's 8192 bytes.
const TABLE: [u8; 9000] = [1; 9000]
static var i: usize = 3

fn main() -> u8 { TABLE[i] }
