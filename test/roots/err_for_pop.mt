// mote: check
// T2: a loop over a shrinkable array holds it for the whole loop.
fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    var t: u8 = 0
    // error@+1: the loop continues over local 's' after it was truncated on line 10
    for x in s {
        t +%= x
        s.pop()
    }
    t
}
