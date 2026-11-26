// mote: check --host macos-aarch64
// Every operation of docs/simd.md §3 on vectors of 16 and 32 bytes of
// several lane types, for test/simd/ops_*.mt to build with each backend's
// table (§5.4): each function is kept (its result goes to a static), so
// every native, split and scalar path of the selection runs.
use std.simd

type B16 = simd.Simd(u8, 16)
type S8 = simd.Simd(i8, 16)
type H8 = simd.Simd(i16, 8)
type U16x8 = simd.Simd(u16, 8)
type W4 = simd.Simd(u32, 4)
type I4 = simd.Simd(i32, 4)
type D2 = simd.Simd(i64, 2)
type U2 = simd.Simd(u64, 2)
type F4 = simd.Simd(f32, 4)
type F2 = simd.Simd(f64, 2)
type B32 = simd.Simd(u8, 32)
type W8 = simd.Simd(i32, 8)
type F8 = simd.Simd(f32, 8)

static var IN: [u8; 64] = [3; 64]
static var I32S: [i32; 16] = [-5; 16]
static var F32S: [f32; 16] = [1.5; 16]
static var OUT: [u64; 32] = [0; 32]
static var FOUT: [f32; 8] = [0.0; 8]
static var DOUT: [f64; 2] = [0.0; 2]
static var BYTES: [u8; 64] = [0; 64]

fn bytes(a: B16, b: B16, n: u32) -> u64 {
    let c = (a +% b) -% (a & b) | (a ^ b)
    let m = (c == a) | (c != b)
    let lt = (a < b) & (a <= b)
    let gt = (a > b) ^ (a >= b)
    let s = m.select(c.min(b), c.max(a))
    let t = (~s) +% lt.bits() +% gt.bits()
    let r = t.shuffle([15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0])
    var x: u64 = r.sum() + r.reduce_add() as u64 + r.reduce_min() as u64 + r.reduce_max() as u64
    x += (r.reduce_and() ^ r.reduce_or() ^ r.reduce_xor()) as u64
    x += r.lane(3) as u64 + r.with_lane(5, 7).lane(5) as u64 + m.count() as u64
    if m.any() {
        x += 1
    }
    if lt.all() {
        x += 2
    }
    x + (a << 2).sum() + (b >> n).sum()
}

fn signed(a: S8, h: H8, u: U16x8, n: u32) -> i64 {
    let m = (a < S8.splat(0)).select(-a, a.max(S8.splat(1)).min(S8.splat(100)))
    let k = h *% h +% (h >> 3) -% (h << n)
    let w = (u *% u).max(u >> 1).min(U16x8.splat(9000))
    let lt = (k < H8.splat(5)).bits()
    m.sum() + k.sum() + (w >> n).sum() as i64 + lt.sum() as i64 + k.reduce_min() as i64 +
        k.reduce_max() as i64 + (-k).lane(2) as i64 + (u < U16x8.splat(4)).count() as i64
}

fn words(a: W4, b: I4, d: D2, e: U2, n: u32) -> u64 {
    let c = (a *% a) +% (a >> n) -% (a << 1)
    let x = (b *% b).min(b).max(-b) +% (b >> 2)
    let y = (d +% d) -% (d << 3) +% (d >> 1)
    let z = (e >> 3) +% (e << n) ^ (e & U2.splat(255))
    let s = (b < I4.splat(0)).select(x, -x)
    let g = (d > D2.splat(1)).bits() +% (e == U2.splat(4)).bits()
    let h = c.shuffle([3, 2, 1, 0]).dot_add(B16.splat(2), B16.splat(3))
    c.sum() + x.sum() as u64 + y.sum() as u64 + z.sum() + s.sum() as u64 + g.sum() + h.sum() +
        c.reduce_min() as u64 + c.reduce_max() as u64 + c.with_lane(1, 9).lane(1) as u64 +
        (c != W4.splat(2)).count() as u64 + y.reduce_add() as u64 + (y < D2.splat(0)).count() as u64
}

fn floats(f: F4, g: F2) -> f32 {
    let a = f * 2.0 + f / 3.0 - (-f)
    let m = (a < f) | (a <= f) | (a > f) | (a >= f) | (a == f) | (a != f)
    let b = m.select(a.min(f), a.max(f))
    let c = b.shuffle([1, 0, 3, 2])
    let h = g * g + g / 2.0 - (-g)
    let k = (h < g).select(h.min(g), h.max(g))
    DOUT[0] = k.reduce_add()
    FOUT[0] = c.with_lane(2, 0.5).lane(2)
    c.reduce_add() + (a > F4.splat(1.0)).count() as f32
}

fn wide(a: B32, w: W8, f: F8, n: u32) -> u64 {
    let c = (a +% a) -% (a ^ B32.splat(7))
    let m = (c == a) | (c > a)
    let d = m.select(c, a.min(c).max(a))
    let x = w *% w +% (w >> n) -% (-w)
    let y = (x < W8.splat(3)).select(x, x.max(W8.splat(-4)))
    let g = f * f - f / 2.0 + f
    let h = (g < f).select(g.min(f), g.max(f))
    FOUT[1] = h.reduce_add()
    d.sum() + y.sum() as u64 + (y == W8.splat(9)).count() as u64 + d.lane(17) as u64 +
        d.with_lane(30, 1).sum() + (d < B32.splat(4)).count() as u64 + m.bits().sum()
}

fn mem(n: u32) -> u64 {
    let a = B16.load(&IN, 0)
    let b = B32.load(&IN, 32)
    (a +% B16.splat(1)).store(&mut BYTES, 0)
    (b +% B32.splat(2)).store(&mut BYTES, 32)
    let g = I4.gather(&I32S, W4.from([0, 3, 5, 15]))
    let f = F4.load(&F32S, 4) * 2.0
    f.store(&mut F32S, 8)
    let arr = (a ^ B16.splat(n as u8)).to_array()
    BYTES[63] = arr[2]
    a.sum() + b.sum() + g.sum() as u64
}

pub fn all(n: u32) {
    let a = B16.load(&IN, 0)
    let b = B16.splat(n as u8)
    OUT[0] = bytes(a, b, n)
    OUT[1] = signed(S8.splat(-3), H8.splat(7), U16x8.splat(300), n) as u64
    OUT[2] = words(W4.splat(n), I4.splat(-9), D2.splat(-2), U2.splat(5), n)
    FOUT[2] = floats(F4.splat(1.25), F2.splat(0.5))
    OUT[3] = wide(B32.load(&IN, 0), W8.splat(-3), F8.splat(2.5), n)
    OUT[4] = mem(n)
}
