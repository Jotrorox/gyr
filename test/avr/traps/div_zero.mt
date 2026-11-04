// mote: check --target attiny85
// A division by zero traps with reason 2, div_zero (docs/avr.md §6.4, §7); div_zero.run.sim checks the reason in the
// reserved word's high byte.
static var a: u16 = 1000
static var b: u16 = 0
static var q: u16 = 0

fn main() -> never {
    q = a / b
    loop {}
}
