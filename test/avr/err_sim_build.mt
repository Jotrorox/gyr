// mote: build --target attiny85 --asm
// A program the backend refuses (docs/avr.md §10); err_sim_build.run.sim
// shows that mote sim reports the build's errors and runs nothing.
// error@+1: a static in eeprom memory is not supported by the AVR backend
static level: u8 in eeprom = 3

static var out: u8 = 0

fn main() -> never {
    out = level
    loop {}
}
