// mote: check
// while let over pop drains a stack.
fn drain(s: &mut [u8; ..8]) -> u16 {
    var t: u16 = 0
    while let Some(x) = s.pop() { t += x as u16 }
    t
}
