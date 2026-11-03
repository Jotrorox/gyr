// mote: check
// A generic over a slice, instantiated from the argument.
fn sum<T: Int>(xs: &[T]) -> T {
    var t: T = 0
    for x in xs { t = t + x }
    t
}
fn f() -> u16 {
    let a: [u16; 3] = [1, 2, 3]
    sum(&a)
}
