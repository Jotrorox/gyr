// mote: size --stacks
// Without [memory] data the region is a quarter of the part's RAM
// (docs/stacks.md §5): 512 of the ATmega328P's 2048 bytes, and 66 KB, cut
// to the 64 KB a region may have, on the RP2040. The checked stack takes
// all of it.
fn main() {
    var xs: [u8; >..] = []
    var n: u8 = 0
    while n < 100 {
        xs.push(n)
        n += 1
    }
    assert(xs.len() == 100)
}
