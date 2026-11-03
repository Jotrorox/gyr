// mote: check --roots
// Different arrays: no overlap, no error.
fn bump(a: &mut [u8; >..<], e: &u8) -> u8 {
    a.pop()
    e +% 1
}

fn main() -> u8 {
    var s: [u8; >..<] = []
    var t: [u8; >..<] = []
    s.push(1)
    t.push(2)
    bump(&mut s, &t[0])
}
