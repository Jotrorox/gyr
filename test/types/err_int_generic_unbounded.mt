// mote: check
fn f<T>(a: T, b: T) -> T {
    // error@+1: '+' needs integers; 'T' is not bounded by Int
    a + b
}
