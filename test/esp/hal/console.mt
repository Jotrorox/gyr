// mote: check --std ../../../std --target esp32c3
// hal.uart and hal.usbjtag on the ESP32-C3 (docs/manifest.md §24.6):
// std.fmt's logger on the USB-Serial-JTAG console (no baud), UART0 on
// GPIO21 and GPIO20 at 115200 baud through the matrix, and both receivers.
use fmt
use hal.{timer, uart, usbjtag}

fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    var echo = uart.tx(GPIO21, baud = 115200)
    var rx = uart.rx(GPIO20, baud = 115200)
    var host = usbjtag.rx()
    var n: u16 = 0
    loop {
        n +%= 1
        log.info("tick {}", n)
        let b = rx.read().block()
        echo.write(b).block()
        let h = host.read().block()
        echo.write(h).block()
        timer.delay(1.s())
    }
}
