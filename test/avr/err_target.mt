// mote: build --target atmega328p --asm
// The Phase 1 backend generates code for avr25 parts with at most 8 KiB
// of flash (docs/avr.md §1): the ATmega328P is avr5 with 32 KiB.
fn main() -> never { loop {} }
