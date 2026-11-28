// mote: check
// opt = "speed" on an AArch64 host, round 2 (docs/host.md §17): a
// function's early exits without its frame (shrink-wrapping), copies that
// share a register, a loop's division and float constants in registers.
// Each test computes through one of them and asserts the result; the
// inputs come from statics, so that no constant folds them away. The last
// test's check in a frameless block must trap at its line.
static var W1: u32 = 1
static var WSEED: u64 = 12345
static var WW: [u32; 8] = [5, 0xFFFF_FFFF, 7, 2, 0xFFFF_FFFF, 9, 1, 3]

struct Kid { l: u32, r: u32 }

// the leaves (both children absent) return before the frame is made; the
// others make it in a landing and call themselves
#[recursive(max_depth = 8)]
fn count(t: &[Kid], n: u32) -> u64 {
    let l = t[n].l
    if l == 0xFFFF_FFFF { return 1 }
    let r = t[n].r
    if r == 0xFFFF_FFFF { return 1 }
    1 + count(t, l) + count(t, r)
}

enum Ex {
    Num { v: i32 },
    Add { l: u32, r: u32 },
    Neg { of: u32 },
}

// the arms meet at the ret: a number's arm returns by itself, frameless
#[recursive(max_depth = 8)]
fn value(t: &[Ex], e: u32, p: i64) -> i64 {
    match &t[e] {
        Ex.Num { v } => (v as i64 + p) % 1000003,
        Ex.Add { l, r } => (value(t, l, p) + value(t, r, p)) % 1000003,
        Ex.Neg { of } => (1000003 - value(t, of, p)) % 1000003,
    }
}

// no call at all, a check its only reason for a frame: none is made
fn pick(s: &[u32], i: usize) -> u32 { s[i] *% 3 + 1 }

// more values live across the early exit than caller-saved registers:
// shrink-wrapped or not, the same result
fn many(s: &[u32; 8], k: u32) -> u32 {
    let a = s[0] + k
    let b = s[2] + k
    let c = s[3] + k
    let d = s[5] + k
    let e = s[6] + k
    let f = s[7] + k
    if k == 0 { return a + b + c + d + e + f }
    let g = pick(s, 2) + a
    let h = pick(s, 3) + b
    a +% b +% c +% d +% e +% f +% g +% h +% pick(s, 7)
}

#[test]
fn shrink_wrap() {
    let t: [Kid; 7] = [
        Kid { l: 1, r: 2 }, Kid { l: 3, r: 4 }, Kid { l: 5, r: 0xFFFF_FFFF },
        Kid { l: 0xFFFF_FFFF, r: 0xFFFF_FFFF }, Kid { l: 6, r: 6 },
        Kid { l: 0xFFFF_FFFF, r: 0xFFFF_FFFF }, Kid { l: 0xFFFF_FFFF, r: 0xFFFF_FFFF },
    ]
    assert(count(&t, 0) == 7 && count(&t, W1 * 3) == 1 && count(&t, W1 * 4) == 3)
    let x: [Ex; 5] = [
        Ex.Add { l: 1, r: 2 }, Ex.Num { v: 40 }, Ex.Neg { of: 3 }, Ex.Add { l: 4, r: 4 }, Ex.Num { v: 1 },
    ]
    var total: i64 = 0
    for p in 0..4 { total = total + value(&x, W1 - 1, p as i64) }
    assert(total == 146)
    assert(pick(&WW, (W1 * 2) as usize) == 22 && pick(&WW, W1 as usize) == 4294967294)
    assert(many(&WW, 0) == 27 && many(&WW, W1) == 86)
}

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

// r copied into xs_next's temporary and back each step: one register
#[test]
fn biased_copies() {
    var r = WSEED
    var acc: u64 = 0
    for i in 0..1000 {
        r = xs_next(r)
        acc = acc +% (r >> 7) +% i as u64
    }
    assert(r == 0x3FC6DB71BCD53360 && acc == 0xF69B55F09B11697D)
}

// a division's multiplier and a remainder's divisor, unsigned and signed,
// 32 and 64 bits, and float constants, kept in registers through the loop
#[test]
fn loop_constants() {
    var r = WSEED
    var a: u64 = 0
    var b: i64 = 0
    var c: u32 = 0
    var d: i32 = 0
    var f: f32 = 0.0
    var g: f64 = 1.0
    for i in 0..2000 {
        r = xs_next(r)
        a = a +% r % 1600016 +% r / 1000003
        b = b + (r as i64 >> 20) % 1000003 + (r as i64 >> 22) / -77
        c = c +% (r as u32) % 641 +% (r as u32) / 10
        d = d +% ((r >> 40) as i32 - 8000000) % 37 +% ((r >> 40) as i32 - 8000000) / 1000
        f = f * 0.5 + 0.0625
        g = g * 1.0000001 - 0.125
        if f < 0.1 { f = f + 3.0 }
    }
    assert(a == 0x0041C8A0E3F6566E && b == 69529489889 && c == 3727043407 && d == 843724)
    assert(f == 0.125 && g < -249.0 && g > -250.0)
}

struct Duo { a: u32, b: u32 }

struct Trip { x: u64, y: u64, z: u64 }

fn swapped(w: &Trip) -> u64 { w.z *% 3 +% w.y }

fn chain(ps: &mut [Duo; >..], n: u32) -> u64 {
    for i in 0..n { ps.push(Duo { a: i, b: i *% 7 }) }
    var t: u64 = 0
    for i in 0..ps.len() { t = t +% ps[i].a as u64 *% 31 +% ps[i].b as u64 }
    t
}

// two loads or stores one access apart through one base: one ldp or stp,
// the higher first too
#[test]
fn paired_accesses() {
    var ps: [Duo; >..] = []
    assert(chain(&mut ps, W1 * 100) == 188100)
    let w = Trip { x: WSEED, y: WSEED + 1, z: WSEED * 2 }
    assert(swapped(&w) == 86416)
}

// a check in a frameless block traps at its line
#[test]
fn frameless_check_traps() {
    assert(pick(&WW, (W1 * 9) as usize) == 0)
}
