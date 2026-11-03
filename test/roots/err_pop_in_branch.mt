// mote: check
// A pop on one path is enough.
fn main(c: bool) -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    let r = &s[0]
    if c { s.pop() }
    // error@+1: 'r' is used after local 's' was truncated on line 7
    r +% 0
}
