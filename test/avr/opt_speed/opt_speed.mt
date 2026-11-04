// mote: build --target attiny85 --asm
// With [target] opt = "speed" (mote.toml beside this file) the vector
// table points the vectors no #[isr] binds at __bad_interrupt, a reti
// (docs/avr.md §4); TIMER0_OVF goes to its handler.
#[isr(TIMER0_OVF)]
fn tick() {}

fn main() -> never { loop {} }
