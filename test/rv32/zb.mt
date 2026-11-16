// mote: build --target rv32full --sim --asm
// The bit manipulation selections (docs/rv32.md §6.10) on the full test
// part: an element's address by sh2add, x & ~y by andn, x ^ ~y by xnor,
// a narrow result normalised by sext.b, sext.h and zext.h (pack rd, rs,
// zero), a one-bit constant by bseti, a one-bit clear by bclri, a branch on
// one bit beyond andi's reach by bexti, the store of a big-endian u32 by rev8 (a byte-order cast is
// a store's or a load's: `(a as u32be) as u32` is a again). zb_base.mt is the
// same program on the part without them. zb.run.sim checks every value.
static var x: u32 = 0x12345678
static var y: u32 = 0x0F0F0F0F
static var k: u32 = 3
static var t: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
static var c: i8 = -5
static var s: i16 = -300
static var u: u16 = 0xBEEF
static var be: u32be = 0
static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn elem(i: u32) -> u32 { t[i] }
fn not_and(a: u32, b: u32) -> u32 { a & ~b }
fn not_xor(a: u32, b: u32) -> u32 { a ^ ~b }
fn narrow(a: i8, b: i16, d: u16) -> i32 { (a *% 3) as i32 + (b *% 2) as i32 + (d +% 1) as i32 }
fn bit(a: u32) -> u32 { a | 0x0100_0000 }
fn clear(a: u32) -> u32 { a & 0xFFFF_EFFF }
fn test(a: u32) -> u8 { if a & 0x1000_0000 != 0 { 1 } else { 2 } }
fn swap(a: u32) { be = a as u32be }

fn main() {
    check(elem(k) == 4)
    check(not_and(x, y) == 0x10305070)
    check(not_xor(x, y) == 0xE2C4A688)
    check(narrow(c, s, u) == -15 - 600 + 0xBEF0)
    check(bit(x) == 0x13345678)
    check(clear(x) == 0x12345678 & 0xFFFF_EFFF)
    check(test(x) == 1)
    swap(x)
}
