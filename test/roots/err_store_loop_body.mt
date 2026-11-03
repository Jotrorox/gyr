// mote: check
// A local of a loop body ends with each iteration.
fn main() -> u8 {
    let x: u8 = 0
    var last: &u8 = &x
    var i: u8 = 0
    while i < 3 {
        let v: u8 = i
        // error@+1: cannot store a reference to local 'v' in local 'last', which outlives it
        last = &v
        i += 1
    }
    last +% 0
}
