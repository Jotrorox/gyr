// mote: bench --host macos-aarch64
// A root with neither a #[bench] fn nor a fn main has nothing to time
// (docs/tools.md §2.9).
fn helper() -> u8 { 1 }
