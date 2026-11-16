// mote: check --std ../../../std --target esp32c3
// log_temp on the ESP32-C3 (docs/manifest.md §24.6, docs/drivers.md §5):
// the SHT40 driver against hal.i2c's I2C0 behind hal.traits.I2cBus, SDA on
// GPIO5 and SCL on GPIO6; the log on the USB-Serial-JTAG console.
use fmt
use hal.{i2c, timer, usbjtag}
use sht40

fn main() -> never {
    var bus = i2c.i2c(GPIO5, GPIO6)
    var sensor = sht40.new(&mut bus)
    var log = fmt.logger(usbjtag.tx())
    log.info("log_temp: SHT40 at 0x44 on SDA GPIO5, SCL GPIO6")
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
