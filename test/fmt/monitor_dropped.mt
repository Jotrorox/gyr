// mote: flash --target attiny85 --dry-run --monitor --port dropped.sim-capture
// dropped.sim-capture is hello.sim-capture with the seventh byte of the
// records (the low byte of the second record's first argument) lost.
// The second record then reads a bool of 3, which no record holds: the
// decoder drops bytes until a record starts again, and the third record
// comes through (docs/fmt.md §6).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    let count: u16 = 1234
    let delta: i8 = -5
    let big: u32 = 0xDEADBEEF
    log.info("hello")
    log.warn("count = {} ({:x}), delta {}, ok {}", count, count, delta, count > 1000)
    log.error("big {:X} = {}, bits {:b}", big, big, 5 as u8)
    log.debug("{{t}} = {} \u{b5}s, {}", 250 as u8, (-300) as i16)
    loop {}
}
