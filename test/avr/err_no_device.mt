// mote: build --asm
// The backend needs a device manifest (docs/avr.md §1): without --target
// and without a loaded hal.devices module there is none.
fn main() -> never { loop {} }
