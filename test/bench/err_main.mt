// mote: bench --host macos-aarch64
// A root with #[bench] functions declares no fn main: mote bench adds its
// own harness, which selects the bench (docs/tools.md §2.9).
#[bench]
fn b() {}

fn main() {} // error@+0: a root with #[bench] functions declares no fn main: mote bench adds its own (docs/tools.md §2.9)
