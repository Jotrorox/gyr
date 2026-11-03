// mote: check
// error@+1: flash is read-only, so '&mut flash' cannot exist
fn f(x: &mut flash u8) {}
