// mote: flash --target attiny85 --dry-run --monitor --port ../fmt/hello.sim-capture --until soon
// --until takes a number and a unit (docs/flash.md §6).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
