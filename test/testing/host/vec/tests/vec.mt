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
