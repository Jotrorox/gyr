// mote: check
// S1: a reference to an inner local may not be stored in an outer one.
fn main() -> u8 {
    let x: u8 = 1
    var r: &u8 = &x
    {
        let y: u8 = 2
        // error@+1: cannot store a reference to local 'y' in local 'r', which outlives it
        r = &y
    }
    r +% 0
}
