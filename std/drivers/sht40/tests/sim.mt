// The SHT40 driver under `mote test` against std.test.MockI2c (doc.pdf:
// "tests/sim.mt runs in `mote test` against a mock I2cBus";
// docs/drivers.md §3): a good reading, the sensor still measuring, a CRC
// error, no sensor. The words are the sensor's for 23.5 C and 45 %RH
// (S = (T + 45) x 65535 / 175 and (RH + 6) x 65535 / 125, each with its
// CRC-8), and the datasheet's check value.
use std.test
use hal.traits.I2cBus
use sht40

const GOOD: [u8; 13] = [test.W, 0x44, 1, 0xFD,
    test.R, 0x44, 6, 0x64, 0x34, 0x56, 0x68, 0x72, 0x79]

#[test(i2c = GOOD)]
fn reads_celsius<B: I2cBus>(bus: &mut B) {
    var sensor = sht40.new(bus)
    match sensor.read_celsius().block() {
        Ok(t) => assert(t == 23.5),
        Err(_) => assert(false),
    }
}

#[test(i2c = GOOD)]
fn reads_humidity<B: I2cBus>(bus: &mut B) {
    var sensor = sht40.new(bus)
    match sensor.read_humidity().block() {
        Ok(h) => assert(h == 45.0),
        Err(_) => assert(false),
    }
}

#[test(i2c = GOOD)]
fn reads_both<B: I2cBus>(bus: &mut B) {
    var sensor = sht40.new(bus)
    match sensor.read().block() {
        Ok(r) => assert(r.celsius == 23.5 && r.humidity == 45.0),
        Err(_) => assert(false),
    }
}

// The sensor does not acknowledge a read while it measures: the driver
// reads again until it does.
const MEASURING: [u8; 17] = [test.W, 0x44, 1, 0xFD, test.NACK, 0x44, test.NACK, 0x44,
    test.R, 0x44, 6, 0x32, 0xD5, 0x1B, 0xB0, 0x20, 0x96]

#[test(i2c = MEASURING)]
fn waits_while_measuring<B: I2cBus>(bus: &mut B) {
    var sensor = sht40.new(bus)
    match sensor.read().block() {
        Ok(r) => assert(r.celsius == -10.25 && r.humidity == 80.0),
        Err(_) => assert(false),
    }
}

// The temperature's CRC is wrong (0x57 for 0x56).
const BAD_CRC: [u8; 13] = [test.W, 0x44, 1, 0xFD,
    test.R, 0x44, 6, 0x64, 0x34, 0x57, 0x68, 0x72, 0x79]

#[test(i2c = BAD_CRC)]
fn crc_error<B: I2cBus>(bus: &mut B) {
    var sensor = sht40.new(bus)
    match sensor.read_celsius().block() {
        Ok(_) => assert(false),
        Err(e) => assert(e == sht40.Error.Crc),
    }
}

// Nothing acknowledges the command: no sensor at 0x44.
const ABSENT: [u8; 2] = [test.NACK, 0x44]

#[test(i2c = ABSENT)]
fn no_sensor<B: I2cBus>(bus: &mut B) {
    var sensor = sht40.new(bus)
    match sensor.read_celsius().block() {
        Ok(_) => assert(false),
        Err(e) => assert(e == sht40.Error.Nack),
    }
}

// The datasheet's example: the CRC-8 of 0xBE 0xEF is 0x92.
#[test]
fn crc_check_value() {
    assert(sht40.crc8(0xBE, 0xEF) == 0x92)
}
