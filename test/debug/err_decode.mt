// mote: debug --decode --target attiny85 NOPE=1 TCCR0A=0x1ff TCCR0A TCCR0A=0x81 PORTB=7x
// What --decode refuses (docs/debug.md §7.3): a register the part does
// not have, a value wider than the register, an argument without a value
// or with one that is not a number; the good one is still decoded.
fn main() -> never {
    loop {}
}
