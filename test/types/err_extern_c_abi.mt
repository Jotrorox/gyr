// mote: check
// Only the C ABI is known (docs/cabi.md §1).
// error@+1: extern function 'f' names no ABI Mote knows: write extern "C"
extern "Rust" fn f()
