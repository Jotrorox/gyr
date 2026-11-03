// mote: check
// +% -% *% keep the operand type.
fn f(a: u8) -> u8 {
    var s: u8 = a +% 1 -% 2 *% 3
    s +%= a
    s -%= 1
    s
}
