// mote: size --sim
// hal.usi's I2C master at the factory 1 MHz against the simulator's
// SHT40 (docs/sim.md §8.7-§8.9, run by bus.run.sim and nobus.run.sim):
// every path of the model, each step's outcome a bit of GPIOR2 (1: as
// the datasheet says), the first measurement's words in GPIOR0..1.
use hal.{timer, usi}

fn main() {
    var bus = usi.i2c(PB0, PB2)
    var buf: [u8; 8] = [0; 8]
    var ok: u8 = 0
    // A measurement at high repeatability, read when the sensor is done.
    let high: [u8; 1] = [0xFD]
    if bus.write(0x44, &high).block().is_ok() {
        ok = ok | 0x01
    }
    var tries: u8 = 0
    while bus.read(0x44, &mut buf).block().is_err() && tries < 200 {
        tries += 1
    }
    GPIOR0 = buf[0]
    GPIOR1 = buf[1]
    // No device at 0x45; a command the sensor does not know.
    if bus.write(0x45, &high).block().is_err() {
        ok = ok | 0x02
    }
    let unknown: [u8; 1] = [0x12]
    if bus.write(0x44, &unknown).block().is_err() {
        ok = ok | 0x04
    }
    // Medium repeatability and a byte after the command: the byte is refused.
    let two: [u8; 2] = [0xF6, 0x00]
    if bus.write(0x44, &two).block().is_err() {
        ok = ok | 0x08
    }
    timer.delay(5.ms())
    // Two of the six bytes: the rest is gone, so the next read is refused.
    var head: [u8; 2] = [0; 2]
    if bus.read(0x44, &mut head).block().is_ok() && bus.read(0x44, &mut head).block().is_err() {
        ok = ok | 0x10
    }
    // A soft reset with a read after a repeated start: busy, refused.
    let reset: [u8; 1] = [0x94]
    if bus.write_read(0x44, &reset, &mut head).block().is_err() {
        ok = ok | 0x20
    }
    timer.delay(2.ms())
    // Low repeatability; eight bytes read: the two past the six are 0xFF.
    let low: [u8; 1] = [0xE0]
    let _ = bus.write(0x44, &low).block()
    timer.delay(2.ms())
    if bus.read(0x44, &mut buf).block().is_ok() && buf[6] == 0xFF && buf[7] == 0xFF {
        ok = ok | 0x40
    }
    GPIOR2 = ok
    bus.leak()
}
