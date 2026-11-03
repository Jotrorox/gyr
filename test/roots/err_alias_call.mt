// mote: check
// No exclusivity rules: both arguments may name the same array, and then
// the callee truncates what its other argument points into.
fn bump(a: &mut [u8; >..<], e: &u8) -> u8 {
    a.pop()
    e +% 1
}

fn main() -> u8 {
    var s: [u8; >..<] = []
    s.push(1)
    // error@+1: the call of 'bump' truncates local 's' while a reference into it is still in use
    bump(&mut s, &s[0])
}
