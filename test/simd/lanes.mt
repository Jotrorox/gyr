// mote: test --target rp2350
// The operations of docs/simd.md §3 against values worked out by hand: on
// the RP2350's simulator, where every one is the scalar fallback (§5.3),
// and natively by test/simd/run.sh on an AArch64 host (NEON): the same
// answers from both.
use std.simd

type Q4 = simd.Simd(q<8, 8>, 4)
type Bytes = simd.Simd(u8, 16)
type I16 = simd.Simd(i16, 8)
type U32 = simd.Simd(u32, 4)
type W8 = simd.Simd(u32, 8)
type U64 = simd.Simd(u64, 2)

fn kernel(a: Q4, b: Q4, lo: Q4, hi: Q4) -> q<8, 8> {
    let s = a +% b
    let c = (s > hi).select(hi, s)
    let d = (c < lo).select(lo, c)
    d.reduce_add()
}

fn rotate(a: Q4) -> Q4 { a.shuffle([3, 0, 1, 2]) }

#[test]
fn clamps_and_sums() {
    let a = Q4.from([1.5, -2.0, 100.0, 0.25])
    let r = kernel(a, Q4.splat(1.25), Q4.splat(-0.5), Q4.splat(4.0))
    assert(r == 7.75)
}

#[test]
fn lanes() {
    let a = Q4.from([1.5, -2.0, 100.0, 0.25])
    let s = rotate(a)
    assert(s.lane(0) == 0.25)
    assert(s.lane(1) == 1.5)
    assert(a.with_lane(2, 3.0).max(Q4.splat(0.0)).reduce_add() == 4.75)
    assert(a.min(Q4.splat(0.0)).reduce_min() == -2.0)
    assert((a > Q4.splat(0.0)).count() == 3)
    assert((a > Q4.splat(-5.0)).all())
    assert(!(a > Q4.splat(120.0)).any())
}

#[test]
fn bytes() {
    let text = "one\ntwo\nthree\n\nfive\n"
    var buf: [u8; 16] = [0; 16]
    for i in 0..16 { buf[i] = text[i] }
    let v = Bytes.load(&buf, 0)
    let nl = (v == 10).bits()
    assert(nl.sum() == 4 * 255)
    assert((Bytes.splat(0) -% nl).sum() == 4)
    var out: [u8; 16] = [0; 16]
    (v +% 1).store(&mut out, 0)
    assert(out[0] == 112)
    assert(out[3] == 11)
    let r = v.shuffle([15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0])
    assert(r.lane(0) == 102)
    assert(r.lane(15) == 111)
    assert(v.reduce_max() == 119)
    assert((v ^ v).reduce_add() == 0)
}

#[test]
fn signed() {
    let a = I16.from([-3, 7, -32768, 32767, 0, 1, -1, 100])
    let b = I16.splat(2)
    assert((a < b).count() == 5)
    assert((a *% b).lane(1) == 14)
    assert((a *% b).lane(3) == -2)
    assert((a >> 1).lane(0) == -2)
    assert((a << 1).lane(5) == 2)
    assert((-a).lane(7) == -100)
    assert(a.sum() == 103)
    assert(a.reduce_min() == -32768)
    var n: u32 = 3
    assert((a >> n).lane(7) == 12)
    assert((a.max(b) -% b).sum() == 32868)
}

#[test]
fn wide() {
    // simd<u32, 8> is two NEON registers (§5.2)
    let a = W8.from([1, 2, 3, 4, 5, 6, 7, 8])
    let b = a *% a +% W8.splat(1)
    assert(b.reduce_add() == 212)
    assert(b.lane(6) == 50)
    assert((b > W8.splat(20)).count() == 4)
    assert(b.with_lane(7, 0).reduce_max() == 50)
    let c = U32.from([0xffffffff, 1, 2, 3])
    assert(c.sum() == 0x100000005)
    let d = U64.from([0x8000000000000000, 0x8000000000000001])
    assert(d.reduce_add() == 1)
    assert((d >> 63).lane(1) == 1)
}

#[test]
fn floats() {
    let a = simd<f32, 4>.from([1.5, -2.0, 0.25, 8.0])
    let b = a * 2.0 + 1.0
    assert(b.lane(1) == -3.0)
    assert(b.reduce_add() == 19.5)
    assert((b / a).lane(3) == 2.125)
    assert((a < 0.0).count() == 1)
    assert((a == a).all())
    let m = (a > 1.0).select(a, simd<f32, 4>.splat(0.0))
    assert(m.reduce_add() == 9.5)
}

#[test]
fn gathers() {
    let table: [u32; 8] = [10, 11, 12, 13, 14, 15, 16, 17]
    let g = U32.gather(&table, U32.from([7, 0, 3, 3]))
    assert(g.lane(0) == 17)
    assert(g.lane(2) == 13)
    assert(g.reduce_add() == 53)
}
