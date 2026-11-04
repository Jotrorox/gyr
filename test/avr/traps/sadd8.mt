// mote: build --target attiny85 --asm
// A checked `+` of a constant on an i8 that passes 127 traps with reason 1
// (docs/avr.md §6.4): `subi` of the negated constant, then the overflow
// flag of that subtraction, which is the add's (`brvc` skips the trap
// call). sadd8.run.sim checks the reason in the reserved word.
static var a: i8 = 100
static var b: i8 = 0

fn main() -> never {
    var x = a
    x = x + 28
    b = x
    loop {}
}
