// mote: build --target attiny85 -o /dev/null --strip
// The linker reads Thumb and RV32 objects (docs/cabi.md §9): on an AVR
// part a program on the C boundary is refused where it first touches it.
extern "C" {
    // error@+1: 'crc8' is on the C boundary, and the attiny85 links no C: the linker reads Thumb and RV32 objects (docs/cabi.md §9)
    fn crc8(data: &[u8]) -> u8
}

fn main() -> never {
    let d: [u8; 2] = [1, 2]
    var n = crc8(&d)
    loop {
        n += 1
    }
}
