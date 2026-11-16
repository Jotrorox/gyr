// mote: build --sim --asm
// test/thumb/sel/abi.mt for the RV32 backend (docs/rv32.md §6, §13), on this
// directory's test part (mote.toml); abi.run.sim expects every check to pass.
// What it exercises, as written for the Thumb backend:
// The calling convention (docs/thumb.md §5): a u64 after a u32 starts at
// r2 (an even register), one that does not fit goes on the stack 8-aligned;
// the fifth word and after are stacked; a slice is two registers; a 12-byte
// struct after two words is split between r2..r3 and the stack; a slice
// after three words is split, its length the first stacked word; a struct
// of up to 4 bytes comes back in r0 (built in the callee's result slot),
// a larger one through the result address in r0; an unread parameter is
// not set up. abi.run.sim expects every check to pass.
static var seed: u32 = 3

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

struct Rgb { r: u8, g: u8, b: u8 }
struct Tri { a: u32, b: u32, c: u32 }
struct Wide { a: u64, b: u8 }

fn pair(x: u32, y: u64) -> u64 { y +% x as u64 }
fn stacked(a: u32, b: u32, c: u32, d: u32, e: u32, f: u64, g: u8) -> u64 {
    a as u64 +% b as u64 +% c as u64 +% d as u64 +% e as u64 +% f +% g as u64
}
fn total(xs: &[u32], unused: u32) -> u32 {
    var t: u32 = 0
    for x in xs { t = t +% x }
    t
}
fn split(x: u32, y: u32, t: Tri) -> u32 { x +% y +% t.a +% t.b *% 2 +% t.c *% 3 }
fn split_slice(a: u32, b: u32, c: u32, xs: &[u32]) -> u32 { a +% b +% c +% xs.len() as u32 *% 100 +% xs[xs.len() - 1] }
fn rgb(x: u8) -> Rgb { Rgb { r: x, g: x +% 1, b: x +% 2 } }
fn wide(x: u8) -> Wide { Wide { a: x as u64 << 40, b: x } }
fn mix(c: Rgb, w: Wide) -> u64 { c.r as u64 +% c.b as u64 +% w.a +% w.b as u64 }

fn main() {
    let x = seed
    check(pair(x, 0x100000000) == 0x100000003)
    check(stacked(1, 2, 3, 4, x, 0x200000000, 7) == 0x200000000 + 20)
    var arr: [u32; 4] = [x, 10, 20, 30]
    check(total(&arr, x) == 63)
    check(split(x, 1, Tri { a: 10, b: 20, c: 30 }) == 3 + 1 + 10 + 40 + 90)
    check(split_slice(x, 1, 2, &arr) == 3 + 1 + 2 + 400 + 30)
    let c = rgb(x as u8)
    check(c.r == 3 && c.g == 4 && c.b == 5)
    let w = wide(x as u8)
    check(w.a == 0x30000000000 && w.b == 3)
    check(mix(c, w) == 3 + 5 + 0x30000000000 + 3)
}
