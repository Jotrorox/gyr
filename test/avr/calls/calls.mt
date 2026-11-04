// mote: size --sim --target attiny85
// Calls (docs/avr.md §5): arguments in the AVR-GCC registers (up to 18
// bytes) and the rest on the stack, results in r24 and down, aggregates
// through sret and byval, values live across calls in call-saved
// registers or the frame, and recursion. calls.run.sim expects every
// check to pass. mote.toml beside this file sets opt = "debug", so that
// pass inline keeps every call.
static var one: u8 = 1
static var big: u32 = 0x12345678
static var wide: u64 = 0x0102030405060708

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

// Nine one-byte arguments: r24, r22, ..., r8.
fn nine(a: u8, b: u8, c: u8, d: u8, e: u8, f: u8, g: u8, h: u8, i: u8) -> u16 {
    a as u16 + (b as u16) * 2 + (c as u16) * 3 + (d as u16) * 4 + (e as u16) * 5 +
        (f as u16) * 6 + (g as u16) * 7 + (h as u16) * 8 + (i as u16) * 9
}

// Eighteen bytes: a u64 (r25..r18), a u32 (r17..r14), a u16, a u8, a u16.
fn mixed(a: u64, b: u32, c: u16, d: u8, e: u16) -> u64 {
    a +% (b as u64) +% (c as u64) +% (d as u64) +% (e as u64)
}

// Twenty-three bytes: x and y take r25..r10, z does not fit in the two
// registers left, so z, w and v go on the stack, packed in order, z
// first (avr-gcc does the same).
fn stacked(x: u64, y: u64, z: u32, w: u8, v: u16) -> u64 {
    x +% y +% (z as u64) +% (w as u64) * 256 +% (v as u64) * 65536
}

// Stack arguments of a function with a frame and saved registers: they
// lie above its frame, its pushes and the return address.
fn deep(a: u64, b: u64, c: u16, d: u8, e: u32) -> u32 {
    var t: [u8; 40] = [0; 40]
    t[d as usize] = d
    t[39] = 7
    let s = across(d) as u32
    (a as u32) +% (b as u32) +% c as u32 +% e +% t[39] as u32 +% t[d as usize] as u32 +% s
}

// Only stack arguments read: the first nine bytes are a u64 and a u8.
fn tail(a: u64, b: u64, c: u8, d: u8) -> u8 { c +% d }

struct Point { x: i16, y: i16, tag: u8 }

fn make(x: i16, y: i16) -> Point { Point { x: x, y: y, tag: 7 } }

fn sum(p: Point) -> i16 { p.x + p.y + p.tag as i16 }

fn moved(var p: Point, dx: i16) -> Point {
    p.x = p.x + dx
    p
}

#[recursive(max_depth = 10)]   // fib(10) .. fib(1) at once (docs/stack.md §2)
fn fib(n: u8) -> u16 {
    if n < 2 { n as u16 } else { fib(n - 1) + fib(n - 2) }
}

fn ident32(x: u32) -> u32 { x }
fn ident64(x: u64) -> u64 { x }
fn neg16(x: i16) -> i16 { -x }

// Values live across calls: they must survive in call-saved registers or
// the frame.
fn across(k: u8) -> u16 {
    let a = one as u16 + 100
    let b = (k as u16) * 3
    let c = big as u16
    let d = fib(10)
    let e = ident32(big)
    let f = neg16(5)
    a +% b +% c +% d +% (e >> 16) as u16 +% f as u16
}

fn main() {
    check(nine(one, 2, 3, 4, 5, 6, 7, 8, 9) == 285)
    check(mixed(wide, big, 0x1111, one, 0x2222) == 0x01020304173A90B4)
    let p = make(-3, 10)
    check(p.x == -3 && p.y == 10 && p.tag == 7)
    check(sum(p) == 14)
    let q = moved(p, 100)
    check(q.x == 97 && p.x == -3)
    check(fib(12) == 144)
    check(ident32(big) == 0x12345678)
    check(ident64(wide) == 0x0102030405060708)
    check(across(4) == 26959)  // 101 + 12 + 0x5678 + 55 + 0x1234 + 0xfffb, wrapped
    check(stacked(wide, 0x10, big, 0x22, 0x3344) == 0x010203044A7E7F90)
    check(deep(wide, 0x1000, 0x2000, one + 2, big) == 0x173AF6D6)
    check(tail(wide, wide, 3, one) == 4)
}
