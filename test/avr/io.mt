// mote: build --sim --target attiny85 --asm
// Registers (docs/avr.md §6.2): a one-bit field of a register below 0x40
// written with a constant is sbi/cbi; a wider field, or one of a register
// above 0x3f, is read, masked with its read-write bits, merged and
// written; a field whose register has no other read-write bit (TIFR's
// w1c flags) is written without a read; a field written with a value
// computed at run time is shifted and masked; whole registers are in and
// out. io.run.sim checks the pins and the copies main keeps.
static var level: u8 = 1
static var saw: [u8; 4] = [0, 0, 0, 0]

fn main() {
    DDRB.ddb0 = 1
    DDRB.ddb3 = 1
    PORTB.pb0 = 1
    PORTB.pb3 = 1
    PORTB.pb0 = 0
    TCCR0A.wgm0 = 2
    TCCR0B.cs0 = 3
    TCCR0B.cs0 = 1
    TIFR.tov0 = 1
    PORTB.pb4 = level
    saw[0] = PORTB as u8
    saw[1] = TCCR0B as u8
    saw[2] = TCCR0A as u8
    saw[3] = DDRB as u8
}
