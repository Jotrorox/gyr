// mote: size --target attiny85
// async fn main() is "set up, spawn, hand over" on a part (doc.pdf): it
// gives (), and the executor runs on. An async fn main that gives a value
// is the host form and a returning main on a part (docs/avr.md §3).
// error@+1: async fn main returns u8, but the attiny85 cannot exit: a returning main is a compile error on a part; declare it 'async fn main()', which hands over to the executor (an image for the simulator, mote sim or --sim, may return)
async fn main() -> u8 {
    0
}
