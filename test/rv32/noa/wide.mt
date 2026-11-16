// mote: build --sim --asm
// test/thumb/sel/wide.mt for the RV32 backend (docs/rv32.md §6, §13), on this
// directory's test part (mote.toml); wide.run.sim expects every check to pass.
// What it exercises, as written for the Thumb backend:
// 8-byte values as register pairs (docs/thumb.md §6.1, §6.6): adds/adcs,
// subs/sbcs, logic word by word, shifts by constants below and above 32,
// shifts by a register (__shl64, __shr64, __sar64), multiplication
// (__mul64, __umull), division (__udiv64, __div64, __rem64), negation,
// comparisons (cmp of the low words and sbcs of the high ones), the
// checked forms (__ovf_umul64, __ovf_smul64) and widening casts.
// wide.run.sim expects every check to pass.
static var a: u64 = 0x0123456789abcdef
static var b: u64 = 0x00000001fffffffe
static var s: i64 = -1000000000000
static var k: u8 = 40
static var w: u32 = 0xfedcba98

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn addsub(x: u64, y: u64) -> u64 { (x +% y) ^ (x -% y) }
fn logic(x: u64, y: u64) -> u64 { (x & y) | (x ^ 0xff00ff00ff00ff00) }
fn shk(x: u64) -> u64 { (x << 4) ^ (x >> 36) ^ (x << 40) }
fn sar(x: i64) -> i64 { (x >> 3) +% (x >> 40) }
fn shv(x: u64, n: u8, y: i64) -> u64 { (x << n) ^ (x >> n) ^ (y >> n) as u64 }
fn mul(x: u64, y: u64) -> u64 { x *% y }
fn divs(x: u64, y: u64, z: i64) -> u64 { x / y +% x % y +% (z / 7) as u64 +% (z % 7) as u64 }
fn neg(x: i64) -> i64 { -x }
fn lt(x: u64, y: u64, z: i64) -> u8 { (x < y) as u8 + (x >= y) as u8 * 2 + (z < 0) as u8 * 4 + (x == y) as u8 * 8 }
fn checked(x: u64, y: u64, z: i64) -> u8 {
    var r: u8 = 0
    if let Some(_) = x *? y { r = r +% 1 }
    if let Some(_) = y *? 3 { r = r +% 2 }
    if let Some(_) = z *? z { r = r +% 4 }
    if let Some(_) = z *? 1000 { r = r +% 8 }
    r
}
fn widen(x: u32, y: i32) -> u64 { x as u64 +% (y as i64) as u64 }

fn main() {
    check(addsub(a, b) == (0x0123456989abcded ^ 0x0123456589abcdf1))
    check(logic(a, b) == ((0x0123456789abcdef & 0x00000001fffffffe) | (0x0123456789abcdef ^ 0xff00ff00ff00ff00)))
    check(shk(a) == (0x123456789abcdef0 ^ 0x0000000000123456 ^ 0xabcdef0000000000))
    check(sar(s) == -125000000000 + -1)
    check(shv(a, k, s) == (0xabcdef0000000000 ^ 0x0000000000012345 ^ 0xffffffffffffffff))
    check(mul(a, b) == 0x0123456789abcdef *% 0x00000001fffffffe)
    check(divs(a, b, s) == 0x0123456789abcdef / 0x00000001fffffffe +% 0x0123456789abcdef % 0x00000001fffffffe +% 0xffffffdebd0cfdb7 +% 0xffffffffffffffff)
    check(neg(s) == 1000000000000)
    check(lt(a, b, s) == 2 + 4)
    check(checked(a, b, s) == 2 + 8)
    check(widen(w, -5) == 0xfedcba98 - 5)
}
