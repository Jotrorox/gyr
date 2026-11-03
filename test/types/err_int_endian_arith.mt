// mote: check
fn f(x: u16be) -> u16be {
    // error@+1: u16be has a byte order; convert it with 'as' before using '+'
    x + 1
}
