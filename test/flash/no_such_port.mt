// mote: flash --target attiny85 --dry-run --monitor --port nonexistent.capture
// A port that does not exist (docs/flash.md §5).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
