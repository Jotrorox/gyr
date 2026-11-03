// mote: check
fn f(a: i8, b: i16) -> bool {
    // error@+1: mismatched integer types: i8 < i16; Mote never widens implicitly, convert one side with 'as'
    a < b
}
