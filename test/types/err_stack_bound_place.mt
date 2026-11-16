// mote: check
// #[stack_bound] says how much stack C code uses (docs/cabi.md §7).
// error@+1: #[stack_bound] belongs on an extern "C" function or block: it says how much stack the C code uses
#[stack_bound(64)]
fn f() {}
