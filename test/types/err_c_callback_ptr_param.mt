// mote: check
// Mote calls no function pointer (docs/cabi.md §6): a callback cannot take
// one from C.
#[c_callback]
// error@+1: parameter 'next' of #[c_callback] fn step is a function pointer, which Mote cannot call
fn step(next: fn(u32) -> u32) {}
