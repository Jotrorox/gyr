// mote: check
// Assigning a fresh reference after the pop clears the truncation.
fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    s.push(2)
    var r = &s[0]
    s.pop()
    r = &s[0]
    r +% 0
}
