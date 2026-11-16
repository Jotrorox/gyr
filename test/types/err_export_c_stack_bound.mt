// mote: check
// #[stack_bound] says how much stack C code uses: an export is Mote's
// (docs/export.md §1).
// error@+1: #[stack_bound] belongs on an extern "C" function or block: it says how much stack the C code uses
#[stack_bound(64)]
pub extern "C" fn mote_one() -> u32 { 1 }
