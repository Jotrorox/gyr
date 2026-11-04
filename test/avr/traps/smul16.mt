// mote: check --target attiny85
// A signed 16-bit product below MIN traps with reason 1 (docs/avr.md §6.4, §7); smul16.run.sim checks the reason in the
// reserved word's high byte.
static var a: i16 = -200
static var b: i16 = 200
static var p: i16 = 0

fn main() -> never {
    p = a * b
    loop {}
}
