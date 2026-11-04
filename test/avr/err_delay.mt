// mote: build --sim --target attiny85 --asm
// The longest delay is 6 x 2^32 cycles (a 4-byte counter, docs/avr.md
// §6.8); 100 000 s at 1 MHz is 10^11 cycles.
fn main() {
    // error@+1: a delay of more than 6 x 2^32 cycles is not supported by the AVR backend
    100000.s().spin()
}
