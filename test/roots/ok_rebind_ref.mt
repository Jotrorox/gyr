// mote: check
// r = &b rebinds a local reference; it does not store through it.
fn main() -> u8 {
    var a: u8 = 1
    var b: u8 = 2
    var r: &mut u8 = &mut a
    r = &mut b
    r = 9
    a +% b
}
