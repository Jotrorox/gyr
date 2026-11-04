// mote: ir --target attiny85
// The trap handler's hook takes the Trap (docs/avr.md §7).
#[trap]
// error@+1: a #[trap] function is fn on_trap(t: Trap), with hal.power's Trap, and gives nothing back
fn on_trap(code: u8) {}

fn main() -> never { loop {} }
