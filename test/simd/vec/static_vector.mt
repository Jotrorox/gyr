// mote: size --host linux-aarch64
// A native vector read from a static, its global read nowhere else: the
// fold of a part's address (docs/simd.md §6, part_base) walks back from the
// cast to the global, which has no operand, and stops there (it read the
// global's missing operand once: a crash, test/simd/why_rp2350.mt run on a
// host).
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
