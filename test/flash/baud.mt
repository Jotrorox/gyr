// mote: flash --target attiny85 --dry-run --monitor --port ../fmt/hello.sim-capture --baud 19200 --until 1s
// --baud wins over the table's 9600: the capture read at 19200 baud is
// timed twice as fast (docs/flash.md §6). This program's table has one
// record, so the capture's records 2 to 4 (hello.mt's) start no record of
// it and are skipped (docs/fmt.md §6).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
