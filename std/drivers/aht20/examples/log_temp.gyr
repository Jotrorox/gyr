// Reads the AHT20 every two seconds and logs the temperature through
// std.fmt (docs/drivers.md §8), on a Digispark, wired as the SHT40's
// log_temp: the sensor on the USI's pins, SDA P0 (PB0) and SCL P2 (PB2);
// the log on P1 (PB1, the board's LED, which flickers with each record)
// at 115200 baud, where a USB-serial adapter's RX listens. A BMP280 on the
// same breakout (0x76 or 0x77) shares the bus and is left alone.
use fmt
use hal.{timer, uart, usi}
use aht20

fn main() -> never {
    var bus = usi.i2c(PB0, PB2)
    var sensor = aht20.new(&mut bus)
    var log = fmt.logger(uart.soft_tx(PB1, baud = 115200))
    log.info("log_temp: AHT20 at 0x38 on SDA PB0, SCL PB2")
    if sensor.init().block().is_err() {
        log.warn("log_temp: the AHT20 does not answer or calibrate")
    }
    var n: u16 = 0
    loop {
        n +%= 1
        match sensor.read_celsius().block() {
            Ok(t) => log.info("reading {}: {} C", n, t),
            Err(e) => match e {
                aht20.Error.Nack => log.warn("reading {}: the AHT20 does not answer", n),
                aht20.Error.Busy => log.warn("reading {}: the AHT20 stays busy", n),
                aht20.Error.Crc => log.warn("reading {}: CRC error", n),
            },
        }
        timer.delay(2.s())
    }
}
