// mote: check
// Literals take their width from context and must fit it.
const MAX = 1000
fn f() -> u16 {
    let a: u8 = 255
    let b: i8 = -128
    let c: u16 = MAX
    let d: u64 = 0xffff_ffff_ffff_ffff
    let e: u8 = 0b1010_0101
    c + a as u16 + b as u16 + d as u16 + e as u16
}
