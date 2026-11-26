// mote: size --why kernel --target rp2350
// The scalar fallback, as mote size --why reports it (docs/simd.md §5.5):
// the RP2350 has no SIMD table, so every vector of kernel is a register
// per lane and every operation one per lane.
use std.simd

type Q4 = simd.Simd(q<8, 8>, 4)

static var A: [q<8, 8>; 4] = [1.5, 2.0, 100.0, 0.25]
static var OUT: q<8, 8> = 0.0

fn kernel(a: Q4, hi: Q4) -> q<8, 8> {
    let s = a +% a
    (s > hi).select(hi, s).reduce_add()
}

fn main() {
    OUT = kernel(Q4.from(A), Q4.splat(4.0))
}
