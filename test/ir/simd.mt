// mote: ir --after reach --verify --host linux-x86_64
// std.simd and #[dispatch] in the IR (docs/simd.md §4, §8): every
// operation is `intrinsic simd.OP`; a slice's lanes are its element's
// address cast to the vector and loaded, after one bounds check; the
// #[dispatch] function is a body per x86-64 feature it names (neon is
// AArch64's, so none here) and a dispatcher that resolves @count.fn from
// `intrinsic cpu()` at its first call, then `intrinsic call_ptr`.
use std.cpu
use std.simd

type V = simd.Simd(u8, 16)

#[dispatch(avx2, sse2, neon)]
fn count(s: &[u8]) -> u64 {
    let v = V.load(s, 0)
    var n = (v == 10).bits().sum()
    if cpu.has(avx2) {
        n += 1
    }
    n
}

static var BUF: [u8; 16] = [10; 16]

fn main() -> u8 {
    (count(&BUF) % 256) as u8
}
