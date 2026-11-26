// mote: check --host linux-x86_64
// A #[dispatch] feature no table knows is refused, naming the known ones
// (docs/simd.md §8).
// error@+1: unknown CPU feature 'avx512' in #[dispatch]; the features are sse2, sse42, avx2 (x86-64) and neon, dotprod, crc32, aes, sha2 (AArch64)
#[dispatch(avx512, sse2)]
fn f(x: u32) -> u32 { x }

fn main() -> u8 {
    (f(3) % 256) as u8
}
