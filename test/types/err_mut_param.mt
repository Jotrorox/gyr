// mote: check
fn f(n: u8) {
    // error@+1: cannot assign to parameter 'n'; declare it 'var n'
    n = 1
}
