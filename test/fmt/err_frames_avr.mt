// mote: sim --target attiny85 --frames
// mote sim --frames (docs/fmt.md §6.1) decodes frames on the Cortex-M and
// RV32 machines; the AVR simulator refuses it.
fn main() -> never { loop {} }
