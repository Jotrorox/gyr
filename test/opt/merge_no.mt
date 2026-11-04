// mote: ir -v --after mono
// The negative case of merge.mt: with a trapping `+`, sum<u8> checks
// `check_add … : u8` and sum<i8> `check_add … : i8`, which trap at
// different bounds, so the instances are not the same machine code and
// both stay. So do the signed and unsigned comparisons of max<T>.
fn sum<T: Int>(xs: &[T]) -> T {
    var s: T = 0
    for x in xs { s = s + x }
    s
}

fn max<T: Int>(a: T, b: T) -> T {
    if a > b { a } else { b }
}

fn main() -> never {
    let a: [u8; 3] = [1, 2, 3]
    let b: [i8; 3] = [1, -2, 3]
    let x = sum(&a)
    let y = sum(&b)
    let m = max(x, 7)
    let n = max(y, -7)
    loop {}
}
