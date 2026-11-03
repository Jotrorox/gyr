// mote: check
// Every member of the array family, borrowed, is a &[T].
fn sum(xs: &[u8]) -> u8 {
    var t: u8 = 0
    for x in xs { t +%= x }
    t
}

fn f() -> u8 {
    let a: [u8; 4] = [1, 2, 3, 4]
    var b: [u8; ..8] = []
    let c: [u8] = [5, 6]
    sum(&a) +% sum(&b) +% sum(&c) +% sum(&[7, 8])
}
