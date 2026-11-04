// mote: check --target attiny85
// A shift by the width or more traps with reason 3, shift (docs/avr.md §6.4, §7); shift.run.sim checks the reason in the
// reserved word's high byte.
static var a: u16 = 1
static var n: u8 = 16
static var r: u16 = 0

fn main() -> never {
    r = a << n
    loop {}
}
