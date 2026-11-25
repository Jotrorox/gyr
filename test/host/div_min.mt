// mote: build --host linux-aarch64 --asm
// check_div's two failures, a zero divisor and MIN / -1, trap with its one
// reason, div_zero (1, docs/ir.md §5; the AVR's code 2, docs/avr.md §7): both
// calls of the trap below load w0 = 1. The AArch64 backend once trapped
// MIN / -1 as overflow (test/avr/traps/div_min.run.sim in the native corpus).
static var a: i16 = -32768
static var b: i16 = -1

fn main() -> u8 {
    (a / b) as u8
}
