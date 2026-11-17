// mote: check
// Mote calls no function pointer (docs/export.md §1): an export cannot
// take one from C.
// error@+1: parameter 'next' of pub extern "C" fn mote_run is a function pointer, which Mote cannot call
pub extern "C" fn mote_run(next: fn(u32) -> u32) {}
