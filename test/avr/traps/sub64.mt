// mote: check --target attiny85
// A 64-bit subtraction that borrows traps with reason 1 (docs/avr.md §6.4, §7); sub64.run.sim checks the reason in the
// reserved word's high byte.
static var a: u64 = 5
static var b: u64 = 6
static var d: u64 = 0

fn main() -> never {
    d = a - b
    loop {}
}
