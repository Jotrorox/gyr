// mote: check
// [T; ..N] pops give their slot back as well.
fn main() -> u8 {
    var s: [u8; ..4] = []
    s.push(3)
    let e = &s[0]
    s.pop()
    // error@+1: 'e' is used after local 's' was truncated on line 7
    e +% 0
}
