// mote: build --target attiny85 --asm
// The first program of the backend (docs/avr.md §13): the vector table,
// the startup, and main, which has no prologue and loops on the spot.
// first.run.sim runs it for one million cycles.
fn main() -> never { loop {} }
