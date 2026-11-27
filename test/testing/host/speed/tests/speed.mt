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
