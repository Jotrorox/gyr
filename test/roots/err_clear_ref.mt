// mote: check
// clear is a truncation point too.
fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(3)
    let e = &s[0]
    s.clear()
    // error@+1: 'e' is used after local 's' was truncated on line 7
    e +% 0
}
