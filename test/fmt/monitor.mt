// mote: flash --target attiny85 --dry-run --monitor --port hello.sim-capture
// The monitor reads the same records from a capture: the bytes
// hello.mt's run sent on PB2 in the simulator, behind a text line that
// says so (hello.sim-capture). The decoder skips that line (no record
// starts in it) and prints the records, timed by their place at 9600 baud.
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
