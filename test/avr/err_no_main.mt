// mote: build --target attiny85 --asm
// A root module without fn main is a library (docs/passes.md §2): mote ir
// shows it, but there is nothing to build (docs/avr.md §3).
pub fn twice(x: u8) -> u8 { x +% x }
