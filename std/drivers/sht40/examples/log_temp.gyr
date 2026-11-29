// Reads the SHT40 every two seconds and logs the temperature through
// std.fmt (docs/drivers.md §5), on a Digispark: the sensor on the USI's
// pins, SDA P0 (PB0) and SCL P2 (PB2), the only two free ones; the log on
// P1 (PB1, the board's LED, which flickers with each record) at 115200
// baud, where a USB-serial adapter's RX listens. USB keeps PB3 and PB4,
// and PB5 is the reset.
use fmt
use hal.{timer, uart, usi}
use sht40

fn main() -> never {
    var bus = usi.i2c(PB0, PB2)
    var sensor = sht40.new(&mut bus)
    var log = fmt.logger(uart.soft_tx(PB1, baud = 115200))
    log.info("log_temp: SHT40 at 0x44 on SDA PB0, SCL PB2")
    var n: u16 = 0
    loop {
        n +%= 1
        match sensor.read_celsius().block() {
            Ok(t) => log.info("reading {}: {} C", n, t),
            Err(e) => match e {
                sht40.Error.Nack => log.warn("reading {}: the SHT40 does not answer", n),
                sht40.Error.Crc => log.warn("reading {}: CRC error", n),
            },
        }
        timer.delay(2.s())
    }
}
