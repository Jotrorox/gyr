// mote: size --target attiny85
// The logger's flash cost (docs/fmt.md §3): the transmitter for 9600
// baud at 1 MHz, fmt.start (called from three log calls), put_u16 (one
// argument type, in two calls), and main with the three call sites.
use fmt
use hal.uart

static var N: u16 = 0

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("alive")
    log.info("n = {}", N)
    log.info("m = {}", N)
    loop {}
}
