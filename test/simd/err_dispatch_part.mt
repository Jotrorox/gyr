// mote: check --target rp2350
// #[dispatch] is for a host (docs/simd.md §8): a part's features are its
// manifest's, known when it is built, so there is nothing to ask at run
// time.
// error@+1: #[dispatch] is for a host: a part's features are its manifest's, known when it is built (docs/simd.md §8)
#[dispatch(neon)]
fn f(x: u32) -> u32 { x }

fn main() {
    let _ = f(3)
}
