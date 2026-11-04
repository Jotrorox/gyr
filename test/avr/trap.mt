// mote: build --target attiny85 --asm
// An overflow traps (docs/avr.md §7): `x + 10` on a u8 holding 250 fails
// its check_add, whose rcall goes to the overflow stub and the shared
// handler. The handler writes the reserved word (reason 1 in bits 12-15,
// the word address of the faulting rcall in bits 0-11) and resets the part
// through the watchdog; trap.run.sim watches the reset happen and reads
// the reason. The startup of a program with a trap handler clears WDRF
// and stops the watchdog, so the restarted program runs (and traps again).
static var x: u8 = 250
static var ran: u8 = 0

fn main() -> never {
    ran = ran +% 1
    x = x + 10
    loop {}
}
