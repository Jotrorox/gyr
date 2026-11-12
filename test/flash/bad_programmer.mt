// mote: flash --target attiny85 --dry-run --programmer usbasp
// A programmer mote flash does not have (docs/flash.md §2).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
