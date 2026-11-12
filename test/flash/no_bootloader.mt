// mote: flash --target attiny85 --dry-run --programmer micronucleus
// micronucleus without [flash] bootloader: where the image must end is not known (docs/flash.md §2).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
