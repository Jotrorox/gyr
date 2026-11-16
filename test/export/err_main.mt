// mote: build --lib --target rp2040 -o libx.a
// A library's entry points are its exports: fn main is the C program's
// (docs/export.md §2).
pub extern "C" fn mote_one() -> u32 { 1 }

// error@+1: build --lib: the program has fn main; a library's entry points are its exported functions, and the C program has the main
fn main() -> never { loop {} }
