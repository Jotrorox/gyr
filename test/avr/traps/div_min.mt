// mote: check --target attiny85
// Signed MIN / -1 traps under the division check, reason 2 (docs/avr.md §6.4, §7); div_min.run.sim checks the reason in the
// reserved word's high byte.
static var a: i16 = -32768
static var b: i16 = -1
static var q: i16 = 0

fn main() -> never {
    q = a / b
    loop {}
}
