// mote: check
// The header declares every export by its name (docs/export.md §1, §4).
// error@+1: 'register' is a C keyword: the header could not declare it
pub extern "C" fn register(x: u32) -> u32 { x }
