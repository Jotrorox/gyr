// mote: ir --verify
// The C boundary in the IR (docs/ir.md §2, docs/cabi.md §4, §6): an
// extern "C" function is a signature without blocks, called as any
// function; a #[c_callback] fn handed to C is a fnaddr, its address as
// a raw pointer, and an entry point; a raw pointer's is_null compares
// its address with 0.
extern "C" {
    fn each(data: &[u8], f: fn(u32) -> u32) -> u32
    fn next() -> *mut u8
}

#[c_callback]
fn twice(x: u32) -> u32 {
    if next().is_null() { x } else { 2 * x }
}

fn main() {
    let d: [u8; 2] = [1, 2]
    let _ = each(&d, twice)
}
