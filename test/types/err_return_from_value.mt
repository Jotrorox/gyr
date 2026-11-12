// mote: check
// `return from f` without a value needs an f that returns nothing.
fn step(x: u8) {
    // error@+1: 'return from load' needs a value of type u8
    if x == 0 { return from load }
}
fn load(x: u8) -> u8 {
    step(x)
    x
}
