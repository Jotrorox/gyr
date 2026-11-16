// mote: check
// An export is C-callable by its name already (docs/export.md §1).
#[c_callback]
// error@+1: pub extern "C" fn mote_tick is exported: C can call it by name already; drop #[c_callback]
pub extern "C" fn mote_tick(x: u32) -> u32 { x }
