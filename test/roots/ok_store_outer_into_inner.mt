// mote: check
// S1: an inner local may refer to an outer one.
fn main() -> u8 {
    let x: u8 = 1
    var n: u8 = 0
    {
        var r: &u8 = &n
        r = &x
        n = r +% 1
    }
    n
}
