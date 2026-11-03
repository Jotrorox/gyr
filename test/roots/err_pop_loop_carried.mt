// mote: check
// The second iteration uses what the first one truncated.
fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    s.push(2)
    let r = &s[0]
    var t: u8 = 0
    var i: u8 = 0
    while i < 2 {
        // error@+1: 'r' is used after local 's' was truncated on line 13
        t +%= r
        s.pop()
        i += 1
    }
    t
}
