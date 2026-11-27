// mote: check
// opt = "speed" on an AArch64 host (docs/host.md §17): what the speed
// passes and the selector's folds do, run natively by ../../run.sh. Each
// test computes through one of them and asserts the result; the inputs
// come from statics, so that no constant folds them away. The last test
// indexes past its array with a 64-bit index above INT64_MAX, and its
// bounds check must trap: the range analysis tracks 64-bit registers
// (docs/passes.md §5) and must not prove it.
static var ONE: u32 = 1
static var BIG: u64 = 0x8000_0000_0000_0005
static var BYTES: [u8; 16] = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3]

struct Rec {
    x: u32,
    buf: [u8; 8],
    y: u32,
}

fn rotl(v: u32, n: u8) -> u32 { (v << (n & 31)) | (v >> ((32 -% n) & 31)) }

fn rotr64(v: u64, n: u8) -> u64 { (v >> (n & 63)) | (v << ((64 -% n) & 63)) }

// a loop whose test is `a && b`: its first half is the loop's header,
// whose comparison the second half's block writes too (loop rotation)
fn short_circuit(n: usize) -> u32 {
    var s: u32 = 0
    var j: usize = 0
    while j < 8 && j + 3 < n {
        s += BYTES[j] as u32
        j += 1
    }
    s
}

#[test]
fn and_and_loop() {
    let k = ONE as usize
    assert(short_circuit(k * 5) == 4)
    assert(short_circuit(k * 6) == 8)
    assert(short_circuit(k * 100) == 31)
    assert(short_circuit(0) == 0)
}

// a store at a register index may be the element a load reads
fn store_then_load(a: &mut [u32; 4], i: usize) -> u32 {
    a[0] = 1
    a[i] = 5
    a[0]
}

#[test]
fn may_alias() {
    var a: [u32; 4] = [0; 4]
    assert(store_then_load(&mut a, (ONE - 1) as usize) == 5)
    assert(store_then_load(&mut a, ONE as usize) == 1)
}

// the fields of one struct do not overlap: x is forwarded past the
// store into buf, buf[k] read back after it
fn fields(r: &mut Rec, k: usize) -> u32 {
    r.x = ONE + 10
    r.buf[k & 7] = 9
    r.y = r.x + r.buf[k & 7] as u32
    r.x + r.y
}

#[test]
fn disjoint_fields() {
    var r = Rec { x: 0, buf: [0; 8], y: 0 }
    assert(fields(&mut r, 3) == 11 + 20)
    assert(r.buf[3] == 9 && r.y == 20)
}

// a store overwritten later, with a read between, stays
fn overwrite(a: &mut [u32; 4]) -> u32 {
    a[1] = ONE + 2
    let t = a[1]
    a[1] = ONE + 3
    t + a[1]
}

#[test]
fn read_between_stores() {
    var a: [u32; 4] = [0; 4]
    assert(overwrite(&mut a) == 7)
    assert(a[1] == 4)
}

// the same expression on a register written between: two values
#[test]
fn cse_written_between() {
    var x = ONE * 3
    let a = x * 4 + 1
    x = ONE * 5
    let b = x * 4 + 1
    assert(a == 13 && b == 21)
}

#[test]
fn rotates() {
    let v = ONE * 0x8000_0001
    assert(rotl(v, 1) == 3)
    assert(rotl(v, 31) == 0xC000_0000)
    assert(rotr64(BIG, 4) == 0x5800_0000_0000_0000)
    // a signed shift right is arithmetic: no rotate
    let s = (v as i32) >> 1
    assert(s == -1073741824)
    // a rotated operand of a logical operation
    assert((rotl(v, 8) ^ v) == 0x8000_0181)
}

#[test]
fn shifted_operands() {
    let a = ONE * 1000
    let b = ONE * 7
    assert(a - (b << 3) == 944)
    assert(a + (b >> 1) == 1003)
    let neg = (ONE as i32) * -64
    assert((neg >> 3) + 1 == -7)
    assert((a & (b << 4)) == 96)
}

#[test]
fn bic_orn_eon() {
    let a = ONE * 0xF0F0
    let b = ONE * 0x00FF
    assert((a & ~b) == 0xF000)
    assert((a | ~b) == 0xFFFF_FFF0)
    assert((a ^ ~b) == 0xFFFF_0FF0)
    let wide = BIG
    assert((wide & ~(BIG >> 4)) == 0x8000_0000_0000_0005)
    // fewer than 4 bytes: normalised, not folded
    let c = (ONE * 0x0F) as u8
    let d = (ONE * 0xF3) as u8
    assert((c & ~d) == 0x0C)
}

// an index cast from 8, 16 and 32 bits into the element's access
#[test]
fn cast_index() {
    let x = (ONE * 0x13) as u8
    let y = (ONE * 0x1C) as u8
    assert(BYTES[((x ^ y) & 15) as usize] == 3)
    let h = (ONE * 0x1_0002) as u16
    assert(BYTES[(h & 15) as usize] == 4)
    let w = ONE * 0x7000_000B
    assert(BYTES[(w & 15) as usize] == 8)
}

// an invariant computed in a conditional block of a loop
#[test]
fn invariant_in_branch() {
    var s: u32 = 0
    let m = ONE * 6
    for i in 0..10 {
        if i & 1 == 1 {
            s += m * 7 + i as u32
        }
    }
    assert(s == 5 * 42 + 25)
}

// u64 arithmetic near INT64_MAX: wrapped, not proven
#[test]
fn wide_ranges() {
    let b = BIG
    assert(b +% 0x7FFF_FFFF_FFFF_FFFB == 0)
    assert((b >> 60) == 8)
    assert(b > 0x7FFF_FFFF_FFFF_FFFF)
}

// `a || b || c` and `a && b` where they meet: each path branches on what
// it already knows (jump threading, docs/host.md §20)
fn classify(b: u8) -> u32 {
    if b == 32 || b == 10 || b == 13 || b == 9 { return 1 }
    if (b >= 48 && b <= 57) || b == 45 { return 2 }
    if !(b >= 97 && b <= 122) && b != 95 { return 3 }
    4
}

#[test]
fn threaded_conditions() {
    var n: [u32; 5] = [0; 5]
    for v in 0..256 {
        let b = (v as u32 * ONE) as u8
        n[classify(b) as usize] += 1
    }
    assert(n[1] == 4 && n[2] == 11 && n[4] == 27 && n[3] == 214)
    assert(classify(9) == 1 && classify(45) == 2 && classify(95) == 4 && classify(96) == 3)
}

// the same check twice in a block goes, and an index below a slice's
// length plus a small constant fits a usize (docs/passes.md §5): what is
// left still traps past the end
fn window(s: &[u32], i: usize) -> u32 { s[i] + s[i + 1] + s[i + 1] * 2 + s[i + 2] }

#[test]
fn repeated_checks() {
    let a: [u32; 4] = [1, 2, 3, 4]
    assert(window(&a, (ONE - 1) as usize) == 1 + 2 + 4 + 3)
    assert(window(&a, ONE as usize) == 2 + 3 + 6 + 4)
}

#[test]
fn repeated_check_traps() {
    let a: [u32; 4] = [1, 2, 3, 4]
    assert(window(&a, ONE as usize * 2) == 0)
}

#[test]
fn big_index_traps() {
    let i = BIG as usize
    assert(BYTES[i] == 0)
}

// a division or remainder by a constant is a multiply by its reciprocal
// (umulh or smulh and shifts, docs/host.md §17): each against the same
// division by a divisor read from a static (udiv, sdiv), over edge
// dividends and a run of xorshift ones
static var DIV64: [u64; 12] = [3, 5, 7, 10, 14, 641, 1000, 12345678901, 0x8000_0000_0000_0001, 0xFFFF_FFFF_FFFF_FFFE, 6, 1000000007]
static var DIV32: [u32; 8] = [3, 7, 10, 14, 1000, 0x8000_0001, 0xFFFF_FFFE, 25]
static var SDIV: [i64; 10] = [3, -3, 7, -7, 10, 1000000007, 4, -8, 2, 0x4000_0000_0000_0001]
static var EDGE: [u64; 8] = [0, 1, 2, 999, 1000, 1001, 0xFFFF_FFFF_FFFF_FFFF, 0x8000_0000_0000_0000]

fn u64_ok(x: u64) -> bool {
    x / 3 == x / DIV64[0] && x % 3 == x % DIV64[0] && x / 5 == x / DIV64[1] && x % 5 == x % DIV64[1] &&
        x / 7 == x / DIV64[2] && x % 7 == x % DIV64[2] && x / 10 == x / DIV64[3] && x % 10 == x % DIV64[3] &&
        x / 14 == x / DIV64[4] && x % 14 == x % DIV64[4] && x / 641 == x / DIV64[5] &&
        x % 641 == x % DIV64[5] && x / 1000 == x / DIV64[6] && x % 1000 == x % DIV64[6] &&
        x / 12345678901 == x / DIV64[7] && x % 12345678901 == x % DIV64[7] &&
        x / 0x8000_0000_0000_0001 == x / DIV64[8] && x % 0x8000_0000_0000_0001 == x % DIV64[8] &&
        x / 0xFFFF_FFFF_FFFF_FFFE == x / DIV64[9] && x % 0xFFFF_FFFF_FFFF_FFFE == x % DIV64[9] &&
        x / 6 == x / DIV64[10] && x % 6 == x % DIV64[10] && x / 1000000007 == x / DIV64[11] &&
        x % 1000000007 == x % DIV64[11]
}

fn u32_ok(x: u32) -> bool {
    x / 3 == x / DIV32[0] && x % 3 == x % DIV32[0] && x / 7 == x / DIV32[1] && x % 7 == x % DIV32[1] &&
        x / 10 == x / DIV32[2] && x % 10 == x % DIV32[2] && x / 14 == x / DIV32[3] && x % 14 == x % DIV32[3] &&
        x / 1000 == x / DIV32[4] && x % 1000 == x % DIV32[4] && x / 0x8000_0001 == x / DIV32[5] &&
        x % 0x8000_0001 == x % DIV32[5] && x / 0xFFFF_FFFE == x / DIV32[6] &&
        x % 0xFFFF_FFFE == x % DIV32[6] && (x as u16) / 25 == (x as u16) / (DIV32[7] as u16) &&
        (x as u16) % 25 == (x as u16) % (DIV32[7] as u16)
}

fn i64_ok(x: i64) -> bool {
    x / 3 == x / SDIV[0] && x % 3 == x % SDIV[0] && x / -3 == x / SDIV[1] && x % -3 == x % SDIV[1] &&
        x / 7 == x / SDIV[2] && x % 7 == x % SDIV[2] && x / -7 == x / SDIV[3] && x % -7 == x % SDIV[3] &&
        x / 10 == x / SDIV[4] && x % 10 == x % SDIV[4] && x / 1000000007 == x / SDIV[5] &&
        x % 1000000007 == x % SDIV[5] && x / 4 == x / SDIV[6] && x % 4 == x % SDIV[6] &&
        x / -8 == x / SDIV[7] && x % -8 == x % SDIV[7] && x / 2 == x / SDIV[8] && x % 2 == x % SDIV[8] &&
        x / 0x4000_0000_0000_0001 == x / SDIV[9] && x % 0x4000_0000_0000_0001 == x % SDIV[9]
}

fn i32_ok(x: i32) -> bool {
    let y = x as i8
    x / 3 == x / (SDIV[0] as i32) && x % 3 == x % (SDIV[0] as i32) && x / -7 == x / (SDIV[3] as i32) &&
        x % -7 == x % (SDIV[3] as i32) && x / 10 == x / (SDIV[4] as i32) && x % 10 == x % (SDIV[4] as i32) &&
        x / 4 == x / (SDIV[6] as i32) && x % 4 == x % (SDIV[6] as i32) && x / -8 == x / (SDIV[7] as i32) &&
        x % -8 == x % (SDIV[7] as i32) && y / 3 == y / (SDIV[0] as i8) && y % 3 == y % (SDIV[0] as i8) &&
        y / 4 == y / (SDIV[6] as i8) && y % 4 == y % (SDIV[6] as i8)
}

#[test]
fn div_by_constant() {
    for e in EDGE {
        assert(u64_ok(e))
        assert(u32_ok(e as u32))
        if e != 0x8000_0000_0000_0000 { assert(i64_ok(e as i64) && i64_ok(0 - (e as i64))) }
        assert(i32_ok(e as i32) && i32_ok(0 -% (e as i32)))
    }
    assert(i32_ok(-2147483647) && i32_ok(2147483647) && i64_ok(-9223372036854775807))
    var r: u64 = BIG
    for _ in 0..20000 {
        r ^= r << 13
        r ^= r >> 7
        r ^= r << 17
        assert(u64_ok(r))
        assert(u64_ok(r >> 20))
        assert(u32_ok(r as u32))
        assert(i64_ok((r >> 1) as i64) && i64_ok(0 - ((r >> 1) as i64)))
        assert(i32_ok((r >> 33) as i32) && i32_ok(0 - ((r >> 33) as i32)))
    }
}

// a narrow result whose operands' bounds keep it within its type needs
// no normalisation (docs/host.md §17); one that may leave it wraps, a
// loop-carried counter's bound grows to its type's largest value
fn narrow_sums(b: &[u8; 16]) -> u16 {
    var s: u16 = 0
    for i in 0..14 { s = s +% (b[i] as u16 * 2 + b[i + 1] as u16 * 4 + b[i + 2] as u16) }
    s
}

fn fill_count(n: u32) -> u8 {
    var fill: u8 = BYTES[0]
    for _ in 0..n { fill = (fill & 63) + 1 }
    fill
}

#[test]
fn narrow_bounds() {
    assert(narrow_sums(&BYTES) == 508)
    var c: u8 = BYTES[1]
    for _ in 0..300 { c = c +% 1 }
    assert(c == 45)
    var w: u16 = (BYTES[5] as u16) << 13
    w = w +% 0xE000
    assert(w == 0x0000)
    assert(fill_count(ONE * 70) == 9 && fill_count(ONE * 64) == 3)
    let big = BYTES[5] as u8 * 28 + 3
    assert(big == 255 && ((big +% 1) as u32) == 0 && ((big << 1) as u32) == 254)
}

// an or of byte loads at consecutive offsets is one load of 2, 4 or 8
// bytes, reversed for the big-endian order (docs/host.md §17); a store
// between the loads keeps them apart
fn le32(b: &[u8], i: usize) -> u32 {
    (b[i] as u32) | (b[i + 1] as u32) << 8 | (b[i + 2] as u32) << 16 | (b[i + 3] as u32) << 24
}

fn be32(b: &[u8], i: usize) -> u32 {
    (b[i] as u32) << 24 | (b[i + 1] as u32) << 16 | (b[i + 2] as u32) << 8 | b[i + 3] as u32
}

fn le64(b: &[u8; 16]) -> u64 {
    b[3] as u64 | (b[4] as u64) << 8 | (b[5] as u64) << 16 | (b[6] as u64) << 24 | (b[7] as u64) << 32 |
        (b[8] as u64) << 40 | (b[9] as u64) << 48 | (b[10] as u64) << 56
}

fn be16(b: &[u8; 16], i: usize) -> u16 { (b[i] as u16) << 8 | b[i + 1] as u16 }

fn le32_of_u64(b: &[u8; 16]) -> u64 { b[0] as u64 | (b[1] as u64) << 8 | (b[2] as u64) << 16 | (b[3] as u64) << 24 }

fn store_between(b: &mut [u8; 16]) -> u32 {
    let lo = b[0] as u32
    b[1] = 0xEE
    lo | (b[1] as u32) << 8 | (b[2] as u32) << 16 | (b[3] as u32) << 24
}

#[test]
fn combined_loads() {
    let k = ONE as usize
    assert(le32(&BYTES, k) == 0x05010401 && be32(&BYTES, k * 2) == 0x04010509)
    assert(le32(&BYTES, k * 12) == 0x03090709 && be32(&BYTES, 0) == 0x03010401)
    assert(le64(&BYTES) == 0x0503050602090501 && be16(&BYTES, k * 5) == 0x0902)
    assert(le32_of_u64(&BYTES) == 0x01040103)
    var c = BYTES
    assert(store_between(&mut c) == 0x0104EE03)
}

// a field at an offset its size does not divide is ldur/stur; a load
// cast to 64 bits right after it extends itself (ldrsw, ldrsh); an access
// whose address was computed earlier in its block takes [base, #offset]
// (docs/host.md §17)
struct Packed wire {
    tag: u8,
    w: i32,
    h: i16,
    b: i8,
    u: u16,
}

static var PK: Packed = Packed { tag: 7, w: -100000, h: -300, b: -5, u: 65000 }

fn widen_sum(p: &Packed) -> i64 { p.w as i64 + p.h as i64 + p.b as i64 + p.u as i64 + p.tag as i64 }

fn store_odd(p: &mut Packed, k: i32) {
    p.w = k
    p.h = (k / 1000) as i16
    p.u = 3
}

#[test]
fn access_forms() {
    assert(widen_sum(&PK) == 0 - 100000 - 300 - 5 + 65000 + 7)
    var q = PK
    store_odd(&mut q, (ONE as i32) * -123456)
    assert(q.w == -123456 && q.h == -123 && q.u == 3 && q.tag == 7 && q.b == -5)
    assert(widen_sum(&q) == 0 - 123456 - 123 - 5 + 3 + 7)
}

// a loop's spilled values and the constants it needs in a register
// (a mul's, one of several instructions) are loaded once before it, after
// the last call of the block that enters it, and kept in a register the
// loop leaves free (docs/host.md §17)
#[recursive(max_depth = 4)]
fn clobber(n: u32) -> u32 {
    if n == 0 { return 7 }
    clobber(n - 1) + 1
}

fn promoted_after_call(s: &[u8]) -> u64 {
    let c = clobber(ONE)
    var t: u64 = 0
    for i in 0..s.len() { t = (t ^ s[i] as u64) *% 0x9E3779B97F4A7C15 }
    t +% c as u64
}

#[test]
fn loop_promotion() {
    assert(promoted_after_call(&BYTES) == 0x7349F295F2F76CA0)
}
