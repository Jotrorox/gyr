// mote: check
// Arguments by name, in any order.
fn configure(mode: u8, clock: Frequency) -> u8 { mode }
fn f() -> u8 { configure(clock = 4.mhz(), mode = 0) }
