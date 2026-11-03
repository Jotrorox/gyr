// mote: check
// A fresh reference after the pop is fine; so is one used up before it.
fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    s.push(2)
    let a = &s[0]
    let v: u8 = a +% 0
    s.pop()
    let b = &s[0]
    v +% b
}
