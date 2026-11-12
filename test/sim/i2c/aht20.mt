// mote: size --sim
// hal.usi's I2C master at the factory 1 MHz against the simulator's
// AHT20 (docs/sim.md §8.10, run by aht20.run.sim): every path of the
// model, each step's outcome a bit of GPIOR2 (1: as the section says),
// the first measurement's humidity bytes in GPIOR0..1.
use hal.{timer, usi}

fn main() {
    var bus = usi.i2c(PB0, PB2)
    var buf: [u8; 8] = [0; 8]
    var st: [u8; 1] = [0]
    var ok: u8 = 0
    // The status before anything: calibrated, idle.
    if bus.read(0x38, &mut st).block().is_ok() && st[0] == 0x18 {
        ok = ok | 0x01
    }
    // A measurement, read at once: busy, the bytes after the status 0xFF.
    let measure: [u8; 3] = [0xAC, 0x33, 0x00]
    if bus.write(0x38, &measure).block().is_ok() && bus.read(0x38, &mut buf).block().is_ok() &&
        buf[0] == 0x98 && buf[1] == 0xFF {
        ok = ok | 0x02
    }
    // Done after 80 ms: the status, five bytes, the CRC; past them 0xFF.
    timer.delay(80.ms())
    if bus.read(0x38, &mut buf).block().is_ok() && buf[0] == 0x18 && buf[7] == 0xFF {
        ok = ok | 0x04
    }
    GPIOR0 = buf[1]
    GPIOR1 = buf[2]
    // Refused: a command it does not know, a wrong parameter, a wrong
    // last byte.
    let unknown: [u8; 1] = [0x12]
    let param: [u8; 3] = [0xAC, 0x34, 0x00]
    let last: [u8; 3] = [0xBE, 0x08, 0x01]
    if bus.write(0x38, &unknown).block().is_err() && bus.write(0x38, &param).block().is_err() &&
        bus.write(0x38, &last).block().is_err() {
        ok = ok | 0x08
    }
    // The initialisation with a fourth byte: that byte is refused, the
    // initialisation done (busy).
    let init: [u8; 4] = [0xBE, 0x08, 0x00, 0x00]
    if bus.write(0x38, &init).block().is_err() && bus.read(0x38, &mut st).block().is_ok() &&
        st[0] == 0x98 {
        ok = ok | 0x10
    }
    // 0x71 alone is acknowledged, a byte after it is not.
    let status: [u8; 1] = [0x71]
    let status2: [u8; 2] = [0x71, 0x00]
    if bus.write(0x38, &status).block().is_ok() && bus.write(0x38, &status2).block().is_err() {
        ok = ok | 0x20
    }
    // A soft reset, the status after a repeated start: busy.
    timer.delay(20.ms())
    let reset: [u8; 1] = [0xBA]
    if bus.write_read(0x38, &reset, &mut st).block().is_ok() && st[0] == 0x98 {
        ok = ok | 0x40
    }
    // A second measurement, read twice: the same bytes, read out once.
    timer.delay(20.ms())
    let _ = bus.write(0x38, &measure).block()
    timer.delay(80.ms())
    var again: [u8; 7] = [0; 7]
    if bus.read(0x38, &mut buf).block().is_ok() && bus.read(0x38, &mut again).block().is_ok() &&
        again[0] == 0x18 && again[6] == buf[6] {
        ok = ok | 0x80
    }
    GPIOR2 = ok
    bus.leak()
}
