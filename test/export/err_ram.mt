// mote: build --lib --target rp2040 -o libx.a
// #[ram] code is copied to SRAM by the image's startup (docs/export.md §2).
#[ram]
// error@+1: build --lib: #[ram] fn fast is copied to SRAM by the image's startup, and a library has none (docs/export.md §2)
fn fast(x: u32) -> u32 { x * 3 }

pub extern "C" fn mote_fast(x: u32) -> u32 { fast(x) }
