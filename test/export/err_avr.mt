// mote: build --lib --target attiny85 -o libx.a
// --lib makes ELF objects for a C toolchain of a Thumb part (docs/export.md
// §2): an AVR part is refused before anything is built.
pub extern "C" fn mote_one() -> u8 { 1 }
