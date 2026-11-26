// mote: size --why count --host linux-x86_64
// What the stage simd says of a #[dispatch] function's bodies (docs/simd.md
// §5.5): on SSE2 a simd<u8, 32> is two XMM registers, on AVX2 one YMM;
// x86-64's tables have no count of a mask, so it falls back to scalar code
// in both, through memory.
use std.simd

type V = simd.Simd(u8, 32)

#[dispatch(avx2, sse2)]
fn count(s: &[u8]) -> u32 {
    (V.load(s, 0) == 10).count()
}

static var BUF: [u8; 32] = [10; 32]

fn main() -> u8 {
    (count(&BUF) % 256) as u8
}
