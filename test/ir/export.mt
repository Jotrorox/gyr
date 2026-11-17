// mote: ir --verify
// Exported functions in the IR (docs/export.md §1): an ordinary function
// with the flags export and c_callback; handed to C for a fn parameter it
// is a fnaddr, as a #[c_callback] fn is.
extern "C" {
    fn each(data: &[u8], f: fn(u32) -> u32) -> u32
}

pub extern "C" fn mote_twice(x: u32) -> u32 { x *% 2 }

pub extern "C" fn mote_each(data: &[u8]) -> u32 { each(data, mote_twice) }

fn main() -> u32 {
    let d: [u8; 2] = [1, 2]
    mote_each(&d)
}
