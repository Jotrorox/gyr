// mote: build --target huge5 --asm
// huge5 is an avr5 part with 128 KiB of flash, beyond the backend's 64 KiB
// (docs/avr.md §1): one error naming the part.
fn main() -> never { loop {} }
