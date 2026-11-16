// mote: build --sim --asm
// test/thumb/sel/arith.mt for the RV32 backend (docs/rv32.md §6, §13), on this
// directory's test part (mote.toml); arith.run.sim expects every check to pass.
// What it exercises, as written for the Thumb backend:
// 32-bit and narrower arithmetic (docs/thumb.md §6.1): constants of every
// form (movs, movs + mvns, movs + lsls, movs + adds, movs + negs, a
// literal), adds/subs with 3- and 8-bit immediates, the two-address
// and/orr/eor/mul, and with a mask uxtb, two shifts or bics, shifts by a
// register, negs, mvns, normalisation of u8/i8/u16/i16 results, compares
// materialised, ovf_add/ovf_sub (+? -?), fits (try_into) and the
// byte-order casts. The operands are static vars, so nothing folds;
// arith.run.sim expects every check to pass.
static var a: u32 = 0x12345678
static var b: u32 = 3
static var c: u8 = 250
static var d: i8 = -100
static var e: u16 = 0xBEEF
static var f: i16 = -30000
static var n: u8 = 5

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn consts(x: u32) -> u32 { (x & 0xff) + 200 +% (x | 0xffffff00) +% 0x3000 +% 400 +% 0xfffffff0 +% 0x13579bdf }
fn small(x: u32) -> u32 { x + 7 - 5 + 200 - 100 }
fn logic(x: u32, y: u32) -> u32 { (x & y) | (x ^ 0x0f0f) | (y & 0xffff) | (x & 0xfffff000) | (x & 0x3ff) | (y & 0xffffff0f) }
fn shifts(x: u32, k: u8) -> u32 { (x << k) ^ (x >> k) ^ ((x as i32) >> 3) as u32 }
fn narrow(x: u8, y: i8, z: u16, w: i16) -> i32 { (x +% 10) as i32 + (y -% 100) as i32 + (z *% 3) as i32 + (w +% w) as i32 + (~x) as i32 + (-y) as i32 }
fn cmps(x: u32, y: i8) -> u8 { (x > 5) as u8 + (x <= 0x12345678) as u8 + (y < -1) as u8 + (y >= 0) as u8 + (x != 0xfffffffe) as u8 }
fn sums(x: u8, y: i8) -> u8 {
    var k: u8 = 0
    if let Some(s) = x +? 10 { k = k +% s } else { k = k +% 1 }
    if let Some(s) = y -? 100 { k = k +% s as u8 } else { k = k +% 2 }
    if let Some(s) = x *? 2 { k = k +% s } else { k = k +% 4 }
    k
}
fn fit(x: i16) -> u8 {
    var k: u8 = 0
    let p: Option<u8> = x.try_into()
    let q: Option<i8> = x.try_into()
    if let Some(v) = p { k = v }
    if let Some(v) = q { k = k +% v as u8 }
    k
}
fn swap(x: u16, y: u32) -> u32 { (x as u16be) as u32 + ((y as u32be) as u32 >> 24) }
fn neg(b: bool) -> bool { !b }

fn main() {
    check(consts(a) == (0x78 + 200) +% 0xffffff78 +% 0x3000 +% 400 +% 0xfffffff0 +% 0x13579bdf)
    check(small(b) == 105)
    check(logic(a, b) == 0x12345678 & 3 | (0x12345678 ^ 0x0f0f) | 3 | 0x12345000 | 0x278 | 3)
    check(shifts(a, n) == 0x468acf00 ^ 0x0091a2b3 ^ 0x02468acf)
    check(narrow(c, d, e, f) == 4 + 56 + 0x3ccd + 5536 + 5 + 100)
    check(cmps(a, d) == 4)
    check(sums(c, d) == 1 + 2 + 4)
    check(fit(-5) == 0xfb && fit(200) == 200)
    check(swap(e, a) == 0xbeef + 0x12)
    check(neg(c == 3))
}
