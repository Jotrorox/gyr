// mote: build --target rp2040 -o /dev/null
// A returning main is a compile error on a part (docs/thumb.md §3,
// docs/avr.md §3); the simulator may run one (--sim).
// error@+1: fn main returns u8, but the rp2040 cannot exit: a returning main is a compile error on a part; declare it 'fn main() -> never' and end it with a loop (an image for the simulator, mote sim or --sim, may return)
fn main() -> u8 {
    3
}
