// mote: build --sim --target attiny85 -o -
// The statics and the worst-case stack must fit below the reserved bytes
// (docs/stack.md §3): `buf`'s frame does not, on top of 400 bytes of
// statics, though main's frame alone would.
static var big: [u8; 400] = [0; 400]

fn fill(k: u8) -> u8 {
    var buf: [u8; 120] = [0; 120]
    buf[k] = k
    buf[(k +% 1) % 120]
}

fn main() { big[0] = fill(big[1] % 100) }
