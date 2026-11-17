// mote: check
// An export is a boundary of `return … from` (docs/export.md §1,
// docs/calls.md §5.2): C called it.
fn inner(x: u32) -> u32 {
    if x == 0 { return 9 from outer }
    x
}
// error@+1: 'return ... from outer' cannot cross the exported fn 'mote_step' (mote_step -> inner): C called it, and C's frames lie between it and any call of 'outer'
pub extern "C" fn mote_step(x: u32) -> u32 { inner(x) }
fn outer() -> u32 { mote_step(1) }
