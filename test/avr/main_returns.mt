// mote: size --sim --target attiny85
// The image err_main_returns.mt refuses, built for the simulator (--sim,
// docs/avr.md §3): the startup calls main and stops at a break after it.
// main_returns.run.sim runs it.
static var n: u8 = 0

fn main() {
    n = 3
}
