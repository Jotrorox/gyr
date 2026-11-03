// mote: check
fn f(a: u8) -> bool {
    // error@+1: 'as' converts between integer types only; cannot convert u8 to bool
    a as bool
}
