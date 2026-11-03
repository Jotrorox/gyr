// mote: check
fn f(a: u8) -> u8 { a }
fn g() -> u8 {
    // error@+1: f takes 1 argument but 2 were given
    f(1, 2)
}
