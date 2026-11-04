// mote: size --target attiny85 -v
// A whole-register write of a value computed at run time to a register
// that holds the enable of a vector the program does not bind (TIMSK:
// TIMER0_OVF's toie0 among others) cannot be decided, so it is no error,
// but the vector table may not end at the last bound vector (docs/avr.md
// §4): every vector is there, the unused ones at reset (`rjmp 0`, opt =
// "size"), and `mote size -v` says why (this case; vec_full.mt shows the table).
static var mask: u8 = 0

#[isr(PCINT0)]
fn changed() {}

fn main() -> never {
    GIMSK.pcie = 1
    TIMSK = mask
    loop {}
}
