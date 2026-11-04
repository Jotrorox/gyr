// mote: build --sim --target attiny85 --asm
// Loops after pass inline (docs/passes.md §9) and the backend's address
// code (docs/avr.md §6.2): the index of `for x in DATA` (32 elements) and
// the counter of `for i in 0..8` count in one byte, the element's address
// is computed in Z for the lpm that reads it (the byte index with r1 as
// its high byte), `a +% x` is an add in place and `n +% 1` an inc; the
// string's `for` reads a constant slice, so its length is 14 and its
// elements are the flash array's. loops.run.sim checks the results.
const DATA: [u8; 32] = [
    0x4d, 0x6f, 0x74, 0x65, 0x20, 0x6f, 0x6e, 0x20, 0x61, 0x6e, 0x20, 0x41, 0x54, 0x74, 0x69, 0x6e,
    0x79, 0x38, 0x35, 0x3a, 0x20, 0x6f, 0x6e, 0x65, 0x20, 0x63, 0x68, 0x65, 0x63, 0x6b, 0x73, 0x75,
]

static var sum: u8 = 0
static var fletcher: u8 = 0
static var bits: u8 = 0
static var chars: u8 = 0

fn main() {
    var a: u8 = 0
    var b: u8 = 0
    for x in DATA {
        a = a +% x
        b = b +% a
    }
    sum = a
    fletcher = b
    var v: u8 = 0xA5
    var n: u8 = 0
    for i in 0..8 {
        if v & 1 != 0 { n = n +% 1 }
        v = v >> 1
    }
    bits = n
    for c in "Hello, world!\n" {
        if c == 0x6c { chars = chars +% 1 }
    }
}
