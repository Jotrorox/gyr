// mote: build --lib --target rp2040 -o libx.a
// A library with nothing exported (docs/export.md §2): its functions are
// not entry points, so nothing would be in it.
fn one() -> u32 { 1 }
