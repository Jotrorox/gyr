// mote: check
// Compound assignment applies the operator's rules.
fn f() -> u16 {
    var x: u16 = 0
    x += 1
    x <<= 2
    x |= 0x80
    x
}
