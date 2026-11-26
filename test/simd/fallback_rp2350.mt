// mote: test --target rp2350
// The scalar fallback (docs/simd.md §5.3): the RP2350 has no SIMD table,
// so a simd<q<8,8>, 4> is four registers and every operation four scalar
// ones, the same results as a host's vector instructions. The kernel
// clamps a + b to [lo, hi] lane by lane and sums the lanes.
use std.simd

type Q4 = simd.Simd(q<8, 8>, 4)
type Bytes = simd.Simd(u8, 16)

fn kernel(a: Q4, b: Q4, lo: Q4, hi: Q4) -> q<8, 8> {
    let s = a +% b
    let c = (s > hi).select(hi, s)
    let d = (c < lo).select(lo, c)
    d.reduce_add()
}

fn shifted(a: Q4) -> Q4 { a.shuffle([3, 0, 1, 2]) }

#[test]
fn clamps_and_sums() {
    let a = Q4.from([1.5, -2.0, 100.0, 0.25])
    let r = kernel(a, Q4.splat(1.25), Q4.splat(-0.5), Q4.splat(4.0))
    assert(r == 7.75)
}

#[test]
fn lanes() {
    let a = Q4.from([1.5, -2.0, 100.0, 0.25])
    let s = shifted(a)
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
}
