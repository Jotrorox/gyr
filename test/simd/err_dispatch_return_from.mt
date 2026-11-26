// mote: check --host macos-aarch64
// A #[dispatch] fn is a boundary of `return … from` (docs/calls.md §5.2,
// docs/simd.md §8): its bodies are called through its pointer.
#[dispatch(neon)]
// error@+1: 'return ... from outer' cannot cross the #[dispatch] fn 'body' (body): its body is called through a pointer
fn body(x: u32) -> u32 {
    if x == 0 { return 9 from outer }
    x
}

fn outer() -> u32 { body(3) }

fn main() -> u8 {
    (outer() % 256) as u8
}
