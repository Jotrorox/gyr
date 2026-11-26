// mote: check --host linux-x86_64
// A #[dispatch] list ends its target's features with the baseline, the
// body every CPU of the arch can run (docs/simd.md §8); neon is AArch64's
// and does not count here.
// error@+1: #[dispatch] on linux-x86_64 needs its baseline sse2 as the last of its x86-64 features, the body every CPU can run
#[dispatch(sse2, avx2, neon)]
fn f(x: u32) -> u32 { x }

fn main() -> u8 {
    (f(3) % 256) as u8
}
