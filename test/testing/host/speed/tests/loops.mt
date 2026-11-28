// mote: check
// The loop passes of opt = "speed" on an AArch64 host (docs/host.md §17,
// docs/passes.md §5.1), run natively by ../../run.sh: a capacity array's
// length is a fact while nothing that may change it runs, a counted loop
// is copied without the bounds checks of its affine indices and the
// overflow checks of its sums behind a guard, an array's elements are a
// slice across a loop, u8 and u16 arithmetic runs in 32 bits, loads are
// forwarded across a block's edge and hoisted out of loops. Each test
// computes through one and asserts the result; inputs come from statics.
// The tests that end in `_traps` take the loop as it was, whose check
// must fail where it failed before.
static var UNIT: u32 = 1
static var LOOPS: u32 = 3
static var NEAR_MAX: i64 = 0x7fff_ffff_ffff_ff00

// a 3x3 stencil of growing arrays, every index affine in x: the copy
// runs, behind a guard on the largest index
fn blur(src: &[u8; >..], dst: &mut [u8; >..], w: u32) {
    for y in 1..w - 1 {
        for x in 1..w - 1 {
            let i = y * w + x
            let s = src[i - w - 1] as u16 + src[i - w] as u16 * 2 + src[i - w + 1] as u16 +
                src[i - 1] as u16 * 2 + src[i] as u16 * 4 + src[i + 1] as u16 * 2 +
                src[i + w - 1] as u16 + src[i + w] as u16 * 2 + src[i + w + 1] as u16
            dst[i] = (s >> 4) as u8
        }
    }
}

fn image(n: u32) -> u32 {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    for i in 0..n * n {
        a.push(((i * 37 + UNIT) % 251) as u8)
        b.push(0)
    }
    blur(&a, &mut b, n)
    var t: u32 = 0
    for v in b { t += v as u32 }
    t
}

#[test]
fn versioned_stencil() {
    assert(image(UNIT * 8) == 4584)
    assert(image(UNIT * 3) == 101)
}

// one element short: the guard fails, the loop as it was traps at the
// last pixel's lower-right neighbour
fn short_image(n: u32) -> u32 {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    for i in 0..n * n - 1 {
        a.push(i as u8)
        b.push(0)
    }
    b.push(0)
    blur(&a, &mut b, n)
    b[n + 1] as u32
}

// a sum in a counted loop: its overflow check goes behind a guard on the
// trips and the sum's start
fn total(xs: &[i32; >..], start: i64) -> i64 {
    var t = start
    for i in 0..xs.len() { t += xs[i] as i64 }
    t
}

fn ints(n: u32) -> [i32; >..] {
    var xs: [i32; >..] = []
    for i in 0..n { xs.push((i * UNIT) as i32 - 2) }
    xs
}

#[test]
fn versioned_sum() {
    let xs = ints(UNIT * 6)
    assert(total(&xs, 0) == 3)
    assert(total(&xs, -5) == -2)
}

// a length read after a push through what may be the same array: no fact
// about the first survives the push
fn grow(a: &[u8; >..], b: &mut [u8; >..]) -> usize {
    let n = a.len()
    b.push(7)
    a.len() + n
}

fn same_array(n: u32) -> usize {
    var x: [u8; >..] = []
    for i in 0..n { x.push(i as u8) }
    grow(&x, &mut x)
}

#[test]
fn length_after_push() {
    assert(same_array(UNIT * 3) == 7)
}

// the length a loop reads while it pushes to another array, and to its own
fn lengths(n: u32) -> usize {
    var a: [u32; >..] = []
    var b: [u32; >..] = []
    for i in 0..n { a.push(i) }
    var s: usize = 0
    for i in 0..a.len() {
        b.push(a[i])
        s += a.len() + b.len()
    }
    var k: u32 = 0
    while k < LOOPS {
        s += a.len()
        a.push(k)
        k += 1
    }
    s
}

#[test]
fn lengths_in_loops() {
    assert(lengths(UNIT * 4) == 4 * 4 + 10 + 4 + 5 + 6)
}

// u8 arithmetic that wraps keeps wrapping; u16 sums that cannot wrap run
// in 32 bits
fn wrapping(n: u32) -> u8 {
    var acc: u8 = 250
    for i in 0..n { acc = acc +% (i as u8) *% 3 }
    acc
}

fn narrow_sum(a: u8, b: u8, c: u8) -> u16 { (a as u16 * 4 + b as u16 * 2 + c as u16) >> 1 }

#[test]
fn narrow_values() {
    assert(wrapping(UNIT * 5) == 24)
    let k = (UNIT * 255) as u8
    assert(narrow_sum(k, k, k) == 892)
    assert(narrow_sum(k - 254, 2, 3) == 5)
}

// a static a loop stores to is no invariant; one it only reads is
static var STEP: u32 = 2

fn steps(n: u32) -> u32 {
    var s: u32 = 0
    for i in 0..n {
        s += STEP
        if i == 1 { STEP = 10 }
    }
    s
}

fn reads(n: u32) -> u32 {
    var s: u32 = 0
    for i in 0..n { s += STEP + i }
    s
}

#[test]
fn statics_in_loops() {
    STEP = 2
    assert(steps(UNIT * 4) == 2 + 2 + 10 + 10)
    assert(reads(UNIT * 3) == 33)
    STEP = 2
}

// a tag read again in the block after its test, and a field read again
// after a store in the one before
enum Shape {
    Dot,
    Line { len: u32 },
    Box { w: u32, h: u32 },
}

fn measure(s: &mut Shape) -> u32 {
    match s {
        Shape.Dot => 1,
        Shape.Line { len } => len,
        Shape.Box { w, h } => w * h,
    }
}

struct P { x: f32, y: f32 }

fn bounce(ps: &mut [P; >..]) -> u32 {
    let zero: f32 = 0.0
    var n: u32 = 0
    for i in 0..ps.len() {
        let p = &mut ps[i]
        p.y = p.y - 2.0
        if p.y < 0.0 {
            p.y = zero - p.y
            n += 1
        }
    }
    n
}

#[test]
fn values_across_blocks() {
    var s = Shape.Box { w: UNIT * 3, h: 4 }
    assert(measure(&mut s) == 12)
    var l = Shape.Line { len: UNIT * 9 }
    assert(measure(&mut l) == 9)
    var ps: [P; >..] = []
    ps.push(P { x: 0.0, y: 1.0 })
    ps.push(P { x: 0.0, y: 5.0 })
    assert(bounce(&mut ps) == 1)
    assert(ps[0].y == 1.0 && ps[1].y == 3.0)
}

#[test]
fn versioned_stencil_traps() {
    assert(short_image(UNIT * 5) == 0)
}

#[test]
fn versioned_sum_traps() {
    let xs = ints(UNIT * 300)
    assert(total(&xs, NEAR_MAX) == 0)
}

// eight bytes of consecutive elements put together little-endian are one
// load; a sub-slice's length is its end minus its start (`(i + 8) - i`)
fn le64_at(s: &[u8], i: usize) -> u64 {
    let c = &s[i..i + 8]
    c[0] as u64 | (c[1] as u64) << 8 | (c[2] as u64) << 16 | (c[3] as u64) << 24 |
        (c[4] as u64) << 32 | (c[5] as u64) << 40 | (c[6] as u64) << 48 | (c[7] as u64) << 56
}

static var DIVS: u64 = 2554242570745
static var WORDS: [u8; 12] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]

#[test]
fn bytes_as_words() {
    let k = UNIT as usize
    assert(le64_at(&WORDS, k - 1) == 0x0807060504030201)
    assert(le64_at(&WORDS, k + 3) == 0x0c0b0a0908070605)
}

// divisions by constants of u32 values: a multiply and a shift
fn divs(n: u32) -> u64 {
    var x: u32 = 2463534242
    var t: u64 = 0
    for i in 0..n {
        x ^= x << 13
        x ^= x >> 17
        x ^= x << 5
        let y = x | (i & 1) * 0xffff_0000
        t +%= (y / 3) as u64 ^ (y % 7) as u64 ^ (y / 10) as u64 ^ (y % 26) as u64
        t +%= (y / 97) as u64 ^ (y % 1000) as u64 ^ (y / 641) as u64 ^ (y % 0x8000_0001) as u64
        t +%= (y % 64) as u64 + (y / 4096) as u64
    }
    t
}

#[test]
fn divisions_by_constants() {
    assert(divs(UNIT * 1000) == DIVS)
}

// an element copied to read two of its fields is read in place; the
// length a push stored is what the next length read gives
struct Pair { a: u32, b: u32, c: [u32; 6] }

fn pairs(n: u32) -> u32 {
    var ps: [Pair; >..] = []
    var last: u32 = 0
    for i in 0..n {
        ps.push(Pair { a: i, b: i * 2, c: [0; 6] })
        last = (ps.len() - 1) as u32
    }
    var t: u32 = last
    for p in &ps { t += p.a + p.b }
    t
}

#[test]
fn copies_and_lengths() {
    assert(pairs(UNIT * 10) == 9 + 135)
}
