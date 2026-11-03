// mote: check
// S1: locals of one block end together, so either may refer to the other.
fn main() -> u8 {
    let a: u8 = 1
    var r: &u8 = &a
    let b: u8 = 2
    r = &b
    r +% 0
}
