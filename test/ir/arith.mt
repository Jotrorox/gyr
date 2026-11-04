// mote: ir --after lower --verify
// Exact-width arithmetic: an 8-bit add is an 8-bit add, and nothing is
// promoted. + - * / % and unary - get a check before the operation;
// +% -% *% get none; +? -? *? branch on ovf_* and build an Option.
fn add8(a: u8, b: u8) -> u8 { a + b }
fn sub16(a: u16, b: u16) -> u16 { a - b }
fn mul32(a: i32, b: i32) -> i32 { a * b }
fn divs(a: i8, b: i8) -> i8 { a / b }
fn rems(a: u16, b: u16) -> u16 { a % b }
fn half(a: u16) -> u16 { a / 2 }
fn neg(a: i16) -> i16 { -a }
fn wrap(a: u8, b: u8) -> u8 { (a +% b) -% (a *% b) }
fn bits(a: u8, b: u8, n: u8) -> u8 { ((a & b) | (a ^ b)) << n >> 1 }
fn flip(a: u16) -> u16 { ~a }
fn sar(a: i8) -> i8 { a >> 2 }
fn maybe(a: u8, b: u8) -> Option<u8> { a +? b }
fn less(a: u16) -> Option<u16> { a -? 1 }
fn times(a: i16) -> Option<i16> { a *? 3 }
fn compound(a: u8) -> u8 {
    var x: u8 = a
    x += 1
    x -%= 2
    x *= 3
    x /= 2
    x %= 7
    x &= 0x0F
    x |= 0x10
    x ^= 0x01
    x <<= 1
    x >>= 2
    x
}
fn untyped() -> u16 {
    let k = 3 * 4 + 1
    let m = -k
    k as u16 + (m + 20) as u16
}
