// mote: build --sim --target attiny85 --asm
// Statics and main's frame must fit the SRAM below the reserved bytes
// (docs/avr.md §2): 600 bytes do not fit the ATtiny85's 510.
static var buf: [u8; 600] = undefined

fn main() -> u8 { buf[0] }
