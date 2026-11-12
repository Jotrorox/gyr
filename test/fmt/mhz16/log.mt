// mote: sim --until 5ms
// The deferred log at 16.5 MHz and 115200 baud: the same records as
// ../hello.mt, ten times as fast.
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 115200))
    let count: u16 = 1234
    log.info("count = {}, fast {}", count, true)
    loop {}
}
