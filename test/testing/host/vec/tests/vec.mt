// mote: check
use std.simd
// The stage vectorize (docs/simd.md §12): each loop of the form it takes
// against the same computation in a loop it leaves alone (counting down),
// at lengths 0 to 70, so that the vector loop, its remainder and the guard's
// "too short" case all run; then each guard failing, where the original
// loop runs and traps at the same place it would have.

// in lanes: a checked sum of i32 widened to i64 (a reduction, §12.2)
fn sum_xor(d: &[i32; >..], p: i32) -> i64 {
    var t: i64 = 0
    for x in d { t += (x ^ p) as i64 }
    t
}

fn sum_xor_ref(d: &[i32; >..], p: i32) -> i64 {
    var t: i64 = 0
    var i = d.len()
    while i > 0 {
        i -= 1
        t += (d[i] ^ p) as i64
    }
    t
}

// in lanes: a 1x3 stencil of bytes widened to u16 and narrowed back
fn smooth(src: &[u8; >..], dst: &mut [u8; >..], n: u32) {
    for x in 1..n - 1 {
        let s = src[x - 1] as u16 + src[x] as u16 * 2 + src[x + 1] as u16
        dst[x] = (s >> 2) as u8
    }
}

fn smooth_ref(src: &[u8; >..], dst: &mut [u8; >..], n: u32) {
    var x = n - 1
    while x > 1 {
        x -= 1
        let s = src[x - 1] as u16 + src[x] as u16 * 2 + src[x + 1] as u16
        dst[x] = (s >> 2) as u8
    }
}

fn fill(a: &mut [i32; >..], n: u32, seed: u32) {
    var r = seed
    for _ in 0..n {
        r ^= r << 13
        r ^= r >> 17
        r ^= r << 5
        a.push((r % 2001) as i32 - 1000)
    }
}

#[test]
fn sums_in_lanes() {
    for n in 0..70 {
        var a: [i32; >..] = []
        fill(&mut a, n, 7 + n)
        assert(sum_xor(&a, 5) == sum_xor_ref(&a, 5))
        assert(sum_xor(&a, -3) == sum_xor_ref(&a, -3))
    }
}

#[test]
fn stencil_in_lanes() {
    for n in 3..70 {
        var a: [u8; >..] = []
        var b: [u8; >..] = []
        var c: [u8; >..] = []
        for k in 0..n {
            a.push((k * 37 + n) as u8)
            b.push(0)
            c.push(0)
        }
        smooth(&a, &mut b, n)
        smooth_ref(&a, &mut c, n)
        for k in 0..n { assert(b[k] == c[k]) }
    }
}

// a guard's sum bound fails (the sum starts near the top of i64): the
// original loop adds, and traps at the element that overflows
fn sum_from(d: &[i32; >..], t0: i64) -> i64 {
    var t: i64 = t0
    for x in d { t += x as i64 }
    t
}

#[test]
fn sum_bound_falls_back() {
    var a: [i32; >..] = []
    for _ in 0..40 { a.push(1) }
    assert(sum_from(&a, 9223372036854775807 - 40) == 9223372036854775807)
}

#[test]
fn sum_overflow_traps() {
    var a: [i32; >..] = []
    for _ in 0..40 { a.push(1) }
    assert(sum_from(&a, 9223372036854775807 - 39) == 0)
}

// a guard's bounds check fails: the loop reads one element past the end,
// and the original loop traps there, after the elements before it
fn copy_shift(src: &[u8; >..], dst: &mut [u8; >..], n: u32) {
    for x in 0..n { dst[x] = src[x + 1] }
}

#[test]
fn bounds_trap_in_place() {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    for k in 0..40 {
        a.push(k as u8)
        b.push(0)
    }
    copy_shift(&a, &mut b, 40)
}

// a versioned loop (its body carries a value, so not in lanes): the checks
// of s[i + k] in its guard, and the original loop's trap when one fails
fn window_sums(s: &[u32], k: usize, n: usize) -> u32 {
    var t: u32 = 0
    var i: usize = 0
    while i < n {
        t = t *% 3 +% s[i + k]
        i += 1
    }
    t
}

fn window_sums_ref(s: &[u32], k: usize, n: usize) -> u32 {
    var t: u32 = 0
    var i: usize = 0
    while i < n {
        if s[i] != 4294967295 { t = t *% 3 +% s[i + k] } else { t = t *% 3 +% s[i + k] }
        i += 1
    }
    t
}

#[test]
fn versioned_checks() {
    var v: [u32; 64] = [0; 64]
    for q in 0..64 { v[q] = q as u32 *% 2654435761 }
    for n in 0..60 { assert(window_sums(&v, 3, n) == window_sums_ref(&v, 3, n)) }
}

#[test]
fn versioned_check_traps() {
    var v: [u32; 64] = [0; 64]
    assert(window_sums(&v, 5, 60) == 0)
}

// a versioned loop with a signed sum beside the carried value: the sum's
// overflow check in the guard too (the trips times its addend's range,
// -100..=155), and the original loop's trap when the start is too near
// the top
fn mixed_sums(s: &[u8], n: usize, t0: i32) -> i32 {
    var h: u32 = 0
    var t = t0
    var i: usize = 0
    while i < n {
        h = h *% 3 +% s[i] as u32
        t += s[i] as i32 - 100
        i += 1
    }
    t +% (h & 1) as i32
}

#[test]
fn versioned_sum() {
    var v: [u8; 64] = [0; 64]
    for q in 0..64 { v[q] = (q * 37 % 256) as u8 }
    for n in 0..64 {
        var h: u32 = 0
        var t: i32 = -5
        for i in 0..n {
            h = h *% 3 +% v[i] as u32
            t += v[i] as i32 - 100
        }
        assert(mixed_sums(&v, n, -5) == t +% (h & 1) as i32)
    }
}

#[test]
fn versioned_sum_traps() {
    var v: [u8; 64] = [255; 64]
    assert(mixed_sums(&v, 64, 2147483647 - 155 * 10) == 0)
}

// an index computed in u32 that wraps inside the loop: the guard's no-wrap
// test fails and the original loop computes it
fn wrap_sum(d: &[u8; >..], base: u32, n: u32) -> u32 {
    var t: u32 = 0
    for x in 0..n { t +%= d[(base +% x) as usize % 64] as u32 }
    t
}

#[test]
fn wrapping_index() {
    var a: [u8; >..] = []
    for k in 0..64 { a.push(k as u8) }
    var t: u32 = 0
    for x in 0..40 { t += ((4294967290 +% x) % 64) as u32 }
    assert(wrap_sum(&a, 4294967290, 40) == t)
}

// fourteen accesses, more than the vector loop's pointers on either host
// (VEC_PTRS_A64, VEC_PTRS_X64): every access keeps its index
fn taps(src: &[u8; >..], dst: &mut [u8; >..], n: u32) {
    for x in 6..n - 7 {
        let s = src[x - 6] as u16 + src[x - 5] as u16 + src[x - 4] as u16 + src[x - 3] as u16 +
            src[x - 2] as u16 + src[x - 1] as u16 + src[x] as u16 + src[x + 1] as u16 +
            src[x + 2] as u16 + src[x + 3] as u16 + src[x + 4] as u16 + src[x + 5] as u16 +
            src[x + 6] as u16
        dst[x] = (s >> 4) as u8
    }
}

fn taps_ref(src: &[u8; >..], dst: &mut [u8; >..], n: u32) {
    var x = n - 7
    while x > 6 {
        x -= 1
        let s = src[x - 6] as u16 + src[x - 5] as u16 + src[x - 4] as u16 + src[x - 3] as u16 +
            src[x - 2] as u16 + src[x - 1] as u16 + src[x] as u16 + src[x + 1] as u16 +
            src[x + 2] as u16 + src[x + 3] as u16 + src[x + 4] as u16 + src[x + 5] as u16 +
            src[x + 6] as u16
        dst[x] = (s >> 4) as u8
    }
}

#[test]
fn many_accesses_in_lanes() {
    for n in 13..90 {
        var a: [u8; >..] = []
        var b: [u8; >..] = []
        var c: [u8; >..] = []
        for k in 0..n {
            a.push((k * 91 + n * 7) as u8)
            b.push(0)
            c.push(0)
        }
        taps(&a, &mut b, n)
        taps_ref(&a, &mut c, n)
        for k in 0..n { assert(b[k] == c[k]) }
    }
}

// an array the body computes (a field of a struct: an invariant there), its
// elements copied in lanes: the guard's overlap test reads a copy of it
struct Row { y: u32, cells: [u8; 40] }

fn put_row(r: &Row, out: &mut [u8; >..]) {
    let base = r.y * 40
    for x in 0..40 { out[base + x] = r.cells[x] }
}

#[test]
fn field_array_in_lanes() {
    var out: [u8; >..] = []
    for _ in 0..200 { out.push(0) }
    var r = Row { y: 2, cells: [0; 40] }
    for k in 0..40 { r.cells[k] = (k * 3 + 1) as u8 }
    put_row(&r, &mut out)
    for k in 0..200 {
        let want: u8 = if k >= 80 && k < 120 { ((k - 80) * 3 + 1) as u8 } else { 0 }
        assert(out[k] == want)
    }
}

// fourteen accesses at offsets known only at run time: fourteen roots, more
// groups than pointers on either host, so each access keeps its index (the
// sum wraps: its checks would be of lanes, which keep a loop out of lanes)
fn taps_at(src: &[u8; >..], dst: &mut [u8; >..], o: &[u32; 14], n: u32) {
    let o0 = o[0]
    let o1 = o[1]
    let o2 = o[2]
    let o3 = o[3]
    let o4 = o[4]
    let o5 = o[5]
    let o6 = o[6]
    let o7 = o[7]
    let o8 = o[8]
    let o9 = o[9]
    let o10 = o[10]
    let o11 = o[11]
    let o12 = o[12]
    let o13 = o[13]
    for x in 0..n {
        let s = src[x +% o0] as u16 +% src[x +% o1] as u16 +% src[x +% o2] as u16 +%
            src[x +% o3] as u16 +% src[x +% o4] as u16 +% src[x +% o5] as u16 +%
            src[x +% o6] as u16 +% src[x +% o7] as u16 +% src[x +% o8] as u16 +%
            src[x +% o9] as u16 +% src[x +% o10] as u16 +% src[x +% o11] as u16 +%
            src[x +% o12] as u16 +% src[x +% o13] as u16
        dst[x] = (s >> 4) as u8
    }
}

#[test]
fn many_roots_in_lanes() {
    var o: [u32; 14] = [0; 14]
    for k in 0..14 { o[k] = (k * 5 % 14) as u32 }
    for n in 0..60 {
        var a: [u8; >..] = []
        var b: [u8; >..] = []
        for k in 0..n + 14 { a.push((k * 37 + 11) as u8) }
        for _ in 0..n { b.push(0) }
        taps_at(&a, &mut b, &o, n)
        for x in 0..n {
            var s: u16 = 0
            for k in 0..14 { s += a[x + o[k]] as u16 }
            assert(b[x] == (s >> 4) as u8)
        }
    }
}

// a native vector read from a static (its address a global, cast): the
// backends' fold of a part's address stops at the global
type U4 = simd.Simd(u32, 4)

static var LANES: [u32; 4] = [1, 2, 3, 4]

#[test]
fn static_vector() {
    let v = U4.from(LANES)
    assert((v +% v).reduce_add() == 20)
}
