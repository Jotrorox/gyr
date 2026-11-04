// mote: stack --target attiny85
// main() -> u8 is "the host form of main() -> never" (doc.pdf): on a part
// it is a compile error for every command that builds the part's image
// (build, size, stack, timing; docs/avr.md §3).
// error@+1: fn main returns u8, but the attiny85 cannot exit: a returning main is a compile error on a part; declare it 'fn main() -> never' and end it with a loop (an image for the simulator, mote sim or --sim, may return)
fn main() -> u8 {
    0
}
