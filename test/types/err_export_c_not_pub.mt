// mote: check
// An extern "C" fn with a body is Mote code C calls: it is exported, and
// says so with pub (docs/export.md §1).
// error@+1: extern "C" fn mote_id has a body, so C calls it: write pub extern "C" fn mote_id to export it, or drop extern "C" to keep it Mote's
extern "C" fn mote_id(x: u32) -> u32 { x }
