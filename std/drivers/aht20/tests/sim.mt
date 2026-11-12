// The AHT20 driver under `mote test` against std.test.MockI2c
// (docs/drivers.md §8): a good reading, the sensor still measuring, init
// with the sensor calibrated and not, a CRC error, no sensor. The bytes are the
// sensor's for 23.5 C and 45 %RH, and -10.25 C and 80 %RH: the status
// 0x18, S_RH = RH x 2^20 / 100 and S_T = (T + 50) x 2^20 / 200 in twenty
// bits each, and the CRC-8 of the six.
use std.test
use hal.traits.I2cBus
use aht20

const GOOD: [u8; 16] = [test.W, 0x38, 3, 0xAC, 0x33, 0x00,
    test.R, 0x38, 7, 0x18, 0x73, 0x33, 0x35, 0xE1, 0x48, 0x54]

#[test(i2c = GOOD)]
fn reads_celsius<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    match sensor.read_celsius().block() {
        Ok(t) => assert(t == 23.5),
        Err(_) => assert(false),
    }
}

#[test(i2c = GOOD)]
fn reads_both<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    match sensor.read().block() {
        Ok(r) => assert(r.celsius == 23.5 && r.humidity == 45.0),
        Err(_) => assert(false),
    }
}

// The status says busy for one read: the driver reads again until it
// does not (and the humidity alone, read_humidity).
const MEASURING: [u8; 26] = [test.W, 0x38, 3, 0xAC, 0x33, 0x00,
    test.R, 0x38, 7, 0x98, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    test.R, 0x38, 7, 0x18, 0xCC, 0xCC, 0xD3, 0x2E, 0x14, 0x1A]

#[test(i2c = MEASURING)]
fn waits_while_measuring<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    match sensor.read_humidity().block() {
        Ok(h) => assert(h == 80.0),
        Err(_) => assert(false),
    }
}

// init: the status says calibrated, so nothing more.
const CALIBRATED: [u8; 4] = [test.R, 0x38, 1, 0x18]

#[test(i2c = CALIBRATED)]
fn init_calibrated<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    assert(sensor.init().block().is_ok())
}

// init: the calibration bit is clear, so the initialisation, and the
// status read until it is no longer busy.
const UNCALIBRATED: [u8; 18] = [test.R, 0x38, 1, 0x10,
    test.W, 0x38, 3, 0xBE, 0x08, 0x00,
    test.R, 0x38, 1, 0x98,
    test.R, 0x38, 1, 0x18]

#[test(i2c = UNCALIBRATED)]
fn init_calibrates<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    assert(sensor.init().block().is_ok())
}

// The CRC is wrong (0x55 for 0x54).
const BAD_CRC: [u8; 16] = [test.W, 0x38, 3, 0xAC, 0x33, 0x00,
    test.R, 0x38, 7, 0x18, 0x73, 0x33, 0x35, 0xE1, 0x48, 0x55]

#[test(i2c = BAD_CRC)]
fn crc_error<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    match sensor.read_celsius().block() {
        Ok(_) => assert(false),
        Err(e) => assert(e == aht20.Error.Crc),
    }
}

// Nothing acknowledges the command: no sensor at 0x38.
const ABSENT: [u8; 2] = [test.NACK, 0x38]

#[test(i2c = ABSENT)]
fn no_sensor<B: I2cBus>(bus: &mut B) {
    var sensor = aht20.new(bus)
    match sensor.read_celsius().block() {
        Ok(_) => assert(false),
        Err(e) => assert(e == aht20.Error.Nack),
    }
}
