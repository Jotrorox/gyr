// mote: check
// A raw pointer is written only in an extern "C" or #[c_callback]
// signature and in a c-layout struct (docs/cabi.md §2).
// error@+1: a raw pointer (*u8) is C's: it is written in an extern "C" or #[c_callback] signature and in a c-layout struct, nowhere else
fn f(p: *u8) {}
