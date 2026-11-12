// mote: flash --target attiny85 --dry-run --monitor --port hello.sim-capture --until 102ms
// --until on a capture is capture time (docs/flash.md §6): at 9600 baud
// a byte takes 10 / 9600 s, so 102 ms ends the stream inside the second
// record's ID, after the first record.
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
