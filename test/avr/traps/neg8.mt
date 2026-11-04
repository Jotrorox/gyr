// mote: check --target attiny85
// Negating i8 MIN traps with reason 1 (docs/avr.md §6.4, §7); neg8.run.sim checks the reason in the
// reserved word's high byte.
static var a: i8 = -128
static var b: i8 = 0

fn main() -> never {
    b = -a
    loop {}
}
