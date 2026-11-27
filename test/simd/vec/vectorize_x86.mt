// mote: ir -v --verify --after vectorize --host linux-x86_64
// The stage vectorize (docs/simd.md §12) on SSE2 (x86-64): a checked sum of i32
// widened to i64 in lanes with its bound in the guard (§12.2), a 1x3 byte
// stencil widened to u16 and narrowed back (a shift folded into each
// widening and into the narrowing, its four bounds checks in the guard),
// a loop it versions (a carried value: not in lanes, its check of s[i + k]
// in the guard, §12.3), and a copy from an array the body computes (a
// field), which the guard's overlap test reads as a copy of its own.

pub fn sum_xor(d: &[i32], p: i32) -> i64 {
    var t: i64 = 0
    for x in d { t += (x ^ p) as i64 }
    t
}

pub fn smooth(src: &[u8], dst: &mut [u8], n: u32) {
    for x in 1..n - 1 {
        let s = src[x - 1] as u16 + src[x] as u16 * 2 + src[x + 1] as u16
        dst[x] = (s >> 2) as u8
    }
}

pub fn window(s: &[u32], k: usize, n: usize) -> u32 {
    var t: u32 = 0
    var i: usize = 0
    while i < n {
        t = t *% 3 +% s[i + k]
        i += 1
    }
    t
}

pub struct Row { y: u32, cells: [u8; 40] }

pub fn put_row(r: &Row, out: &mut [u8]) {
    let base = r.y * 40
    for x in 0..40 { out[base + x] = r.cells[x] }
}
