// mote: check
// A return from the function it is written in is a plain return, from
// its body or from a trailing block written in it; a target that returns
// no Result takes its own result type.
fn each(xs: &[u8], f: fn(u8)) {
    for x in xs { f(x) }
}
fn first_big(xs: &[u8]) -> u8 {
    each(xs) { x => if x > 100 { return x from first_big } }
    if xs.len() == 0 { return 0 from first_big }
    255
}
fn main() {
    let b = first_big(&[1, 200])
}
