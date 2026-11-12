// mote: check
// What follows `from` is the function to return from.
const LOAD: u8 = 1
fn step(x: u8) -> u8 {
    // error@+1: 'return ... from' names the function to return from
    if x == 0 { return 1 from LOAD }
    x
}
