// mote: check --target attiny85
// A 32-bit multiplication that overflows traps with reason 1 (the helper sets T) (docs/avr.md §6.4, §7); mul32.run.sim checks the reason in the
// reserved word's high byte.
static var a: u32 = 100000
static var b: u32 = 100000
static var p: u32 = 0

fn main() -> never {
    p = a * b
    loop {}
}
