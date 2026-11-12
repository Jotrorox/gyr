// mote: flash --monitor table.fmt
// A log table and a program at once: one or the other (docs/flash.md §1).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
