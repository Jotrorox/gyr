// mote: build --target attiny85 --asm
// doc.pdf, "Examples": "a part that cannot exit treats a returning main
// as a compile error" (docs/avr.md §3). An image for the part refuses a
// fn main whose type is not never; mote sim, and --sim, build one for the
// simulator, where main may return (main_returns.run.sim).
static var n: u8 = 0

// error@+1: fn main returns, but the attiny85 cannot exit: a returning main is a compile error on a part; declare it 'fn main() -> never' and end it with a loop (an image for the simulator, mote sim or --sim, may return)
fn main() {
    n = 3
}
