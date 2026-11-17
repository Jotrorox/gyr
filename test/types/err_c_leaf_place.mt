// mote: check
// #[c_leaf] says something of C code: it belongs on an extern "C"
// function (docs/cabi.md §7), not on Mote's own.
// error@+1: #[c_leaf] belongs on an extern "C" function or block, without arguments: it says the C code calls no #[c_callback] fn
#[c_leaf]
fn mine() -> u32 { 1 }
fn main() -> never {
    let _ = mine()
    loop {}
}
