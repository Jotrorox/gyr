// mote: build --sim --target attiny85 --asm
// Aggregates by value (docs/avr.md §5), checked against avr-gcc 14 -Os on
// the same shapes: a result of 1..8 bytes comes back in registers as a
// scalar of its size would (1-2 bytes from r24, 3-4 from r22, 5-8 from
// r18, low byte lowest), a larger one through the hidden sret address in
// r25:r24 (sizes are Mote's layout: S8 is 8 bytes with its u32 first); an argument goes by value, its size rounded up to an even
// number of registers, below the previous one from r26, and on the stack
// once one does not fit above r8. doc.pdf: "Result<(), E> with a one-byte
// E compiles to a single register": its layout is two bytes (tag, E), so
// it comes back in the pair r25:r24 (`ok3`). opt = "debug" keeps every
// call; aggr_abi.run.sim expects every check to pass.
struct S1 { a: u8 }
struct S2 { a: u8, b: u8 }
struct S3 { a: u8, b: u8, c: u8 }
struct S4 { a: u8, b: u8, c: u8, d: u8 }
struct S5 { a: u8, b: u8, c: u8, d: u8, e: u8 }
struct S8 { a: u32, b: u16, c: u8, d: u8 }
struct S9 { a: u8, b: u8, c: u8, d: u8, e: u8, f: u8, g: u8, h: u8, i: u8 }
struct A9 { v: [u8; 9] }
enum E { A, B }

static var seed: u8 = 3

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn r1(x: u8) -> S1 { S1 { a: x } }
fn r2(x: u8) -> S2 { S2 { a: x, b: x +% 1 } }
fn r3(x: u8) -> S3 { S3 { a: x, b: x +% 1, c: x +% 2 } }
fn r4(x: u8) -> S4 { S4 { a: x, b: x +% 1, c: x +% 2, d: x +% 3 } }
fn r5(x: u8) -> S5 { S5 { a: x, b: x +% 1, c: x +% 2, d: x +% 3, e: x +% 4 } }
fn r8(x: u8) -> S8 { S8 { a: x as u32 * 0x01010101, b: 0x1234, c: x, d: 0xEE } }
fn r9(x: u8) -> S9 { S9 { a: x, b: 0, c: 0, d: 0, e: 0, f: 0, g: 0, h: 0, i: 0x99 } }

// a in r24, s from r22 down, z below s.
fn p1(a: u8, s: S1, z: u8) -> u8 { a +% s.a *% 2 +% z *% 3 }
fn p2(a: u8, s: S2, z: u8) -> u8 { a +% s.a *% 2 +% s.b *% 3 +% z *% 5 }
fn p3(a: u8, s: S3, z: u8) -> u8 { a +% s.a *% 2 +% s.b *% 3 +% s.c *% 5 +% z *% 7 }
fn p5(a: u8, s: S5, z: u8) -> u8 { a +% s.a +% s.b +% s.c +% s.d +% s.e *% 2 +% z *% 3 }
fn p8(a: u8, s: S8, z: u8) -> u32 { a as u32 +% s.a +% s.b as u32 +% s.c as u32 +% s.d as u32 +% z as u32 }
// Nine bytes take ten registers, r23..r14 (the low byte in r14), z r12.
fn p9(a: u8, s: S9, z: u8) -> u8 { a +% s.a +% s.e +% s.i *% 2 +% z *% 3 }
// An array field: the parameter lives in a slot of the callee's frame.
fn pa(s: A9, i: usize) -> u8 { s.v[i] +% s.v[8] }
// x and y fill r25..r10; the S5 does not fit r9..r8, so it and k go on
// the stack, the S5 pushed from its bytes in memory.
fn ps(x: u64, y: u64, s: S5, k: u8) -> u8 { x as u8 +% y as u8 +% s.a +% s.e +% k }

// A result filled whole by `fill`: not one its fields reach, so the
// callee builds it in a slot of its own and returns its four bytes.
fn rf(x: u8) -> [u8; 4] { [x; 4] }

fn ok3(x: u8) -> Result<(), E> {
    if x == 3 { return Err(E.B) }
    Ok(())
}

fn main() {
    let x = seed
    check(r1(x).a == 3)
    let b = r2(x)
    check(b.a == 3 && b.b == 4)
    let c = r3(x)
    check(c.a == 3 && c.c == 5)
    let d = r4(x)
    check(d.a == 3 && d.d == 6)
    let e = r5(x)
    check(e.a == 3 && e.e == 7)
    let h = r8(x)
    check(h.a == 0x03030303 && h.b == 0x1234 && h.c == 3 && h.d == 0xEE)
    let n = r9(x)
    check(n.a == 3 && n.e == 0 && n.i == 0x99)
    check(p1(1, r1(x), 2) == 1 + 6 + 6)
    check(p2(1, b, 2) == 1 + 6 + 12 + 10)
    check(p3(1, c, 2) == 1 + 6 + 12 + 25 + 14)
    check(p5(1, e, 2) == 1 + 3 + 4 + 5 + 6 + 14 + 6)
    check(p8(1, h, 2) == 1 + 0x03030303 + 0x1234 + 3 + 0xEE + 2)
    check(p9(1, n, 2) == 1 + 3 + 0x32 + 6)
    var arr = A9 { v: [0; 9] }
    arr.v[2] = x
    arr.v[8] = 10
    check(pa(arr, 2) == 13)
    check(ps(0x0102030405060708, 0x10, e, 1) == 0x08 + 0x10 + 3 + 7 + 1)
    let q = rf(x)
    check(q[0] == 3 && q[3] == 3)
    check(ok3(x).is_err())
    check(ok3(x +% 1).is_ok())
    check(ok3(x) == Err(E.B))
}
