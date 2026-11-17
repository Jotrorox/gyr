// mote: check
// mote_trap is the library's trap hook (docs/export.md §5).
// error@+1: the name mote_trap is the library's trap hook (docs/export.md §5)
pub extern "C" fn mote_trap(code: u32, pc: u32) {}
