// mote: flash --dry-run
// A program that names no part (no --target, no [target] device in a
// mote.toml, no `use hal.devices.…`) is one error, not the HAL's
// registers undefined one by one (docs/flash.md §1); mote build, size,
// stack and timing say the same (test/avr/err_no_device.mt).
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    log.info("hello")
    loop {}
}
