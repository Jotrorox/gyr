// mote: check
// max = N is a constant: it sizes the array's stack at compile time.
fn f(n: usize) -> usize {
    // error@+1: 'max =' needs a constant: a literal, a const or comptime
    var a: [u8; >..] = [] max = n
    a.len()
}
