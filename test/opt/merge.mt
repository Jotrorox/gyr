// mote: ir -v --after mono
// Monomorphisation (docs/passes.md §3): sum<u8> and sum<i8> are
// instantiated when main reaches them, and merge, because `+%` wraps the
// same way for both: the same machine code. The second call now goes to
// sum<u8>, which lists what it absorbed; the verifier accepts the i8
// slice and result in a call of a merged function (same representation).
fn sum<T: Int>(xs: &[T]) -> T {
    var s: T = 0
    for x in xs { s = s +% x }
    s
}

fn main() -> never {
    let a: [u8; 3] = [1, 2, 3]
    let b: [i8; 3] = [1, -2, 3]
    let x = sum(&a)
    let y = sum(&b)
    loop {}
}
