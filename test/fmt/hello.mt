// mote: sim --until 30ms
// Mote source to decoded line, end to end (docs/fmt.md §8): the log
// calls become records (a 2-byte ID, then the arguments in wire layout),
// the soft UART of hal.uart sends them on PB2 at 9600 baud, the
// simulator decodes the pin, and the report prints each record through
// the log table, at the simulator time its first start bit fell.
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
