// mote: check --host macos-aarch64
// What the checker refuses of vectors and masks (docs/simd.md §3): integer
// lanes with a trapping operator, operators and methods a lane type has
// not, a lane number that is no constant.
use std.simd

type V = simd.Simd(u8, 16)
type F = simd.Simd(f32, 4)

fn f(a: V, b: V, x: F, i: usize) -> u8 {
    // error@+1: simd<u8, 16>'s integer lanes wrap: write +% (a SIMD lane does not trap on overflow)
    let c = a + b
    // error@+1: '&' needs integer lanes, found simd<f32, 4>
    let d = x & x
    // error@+1: mask<u8, 16> has '&', '|', '^', '!', '==' and '!=', not '<'
    let e = (a == b) < (a == b)
    // error@+1: 'sum' needs integer lanes, found simd<f32, 4>
    let g = x.sum()
    // error@+1: a lane of simd<u8, 16> is a constant below 16
    a.lane(i)
}

fn main() {}
