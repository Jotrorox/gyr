// mote: check
// Iterating and popping after the loop.
fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    var t: u8 = 0
    for x in s { t +%= x }
    s.pop()
    t
}
