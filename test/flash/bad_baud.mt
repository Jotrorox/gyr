// mote: flash --target attiny85 --dry-run --monitor --port ../fmt/hello.sim-capture --baud fast
// --baud takes a number (docs/flash.md §6).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
