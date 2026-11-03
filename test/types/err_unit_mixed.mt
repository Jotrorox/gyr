// mote: check
fn f(d: Duration, c: Cycles) -> bool {
    // error@+1: mismatched types: Duration < Cycles
    d < c
}
