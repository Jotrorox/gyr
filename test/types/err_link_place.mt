// mote: check
// #[link] names the shared library a C function is imported from: it
// belongs on an extern "C" function or block (docs/cabi.md §1.1), not on
// Mote's own.
// error@+1: #[link] belongs on an extern "C" function or block: it names the shared library the C function is imported from
#[link("user32")]
fn mine() -> u32 { 1 }
fn main() -> never {
    let _ = mine()
    loop {}
}
