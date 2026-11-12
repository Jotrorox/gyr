// std.test under `mote test` (docs/tools.md §2): MockI2c replays its
// script through every method of hal.traits.I2cBus, answers a NACK step
// with Err(Nack), and records what the test did in the script's encoding.
use std.test
use hal.traits.{I2cBus, I2cError}

const ONE_WRITE: [u8; 5] = [test.W, 0x44, 2, 0xAB, 0xCD]

#[test(i2c = ONE_WRITE)]
fn write_matches<B: I2cBus>(bus: &mut B) {
    let data: [u8; 2] = [0xAB, 0xCD]
    assert(bus.write(0x44, &data).block().is_ok())
}

const ONE_READ: [u8; 6] = [test.R, 0x40, 3, 1, 2, 3]

#[test(i2c = ONE_READ)]
fn read_replays<B: I2cBus>(bus: &mut B) {
    var buf: [u8; 3] = [0; 3]
    assert(bus.read(0x40, &mut buf).block().is_ok())
    assert(buf[0] == 1 && buf[1] == 2 && buf[2] == 3)
}

const WRITE_READ: [u8; 9] = [test.W, 0x44, 1, 0xFD, test.R, 0x44, 2, 0x66, 0x93]

#[test(i2c = WRITE_READ)]
fn write_read_is_both<B: I2cBus>(bus: &mut B) {
    let cmd: [u8; 1] = [0xFD]
    var buf: [u8; 2] = [0; 2]
    assert(bus.write_read(0x44, &cmd, &mut buf).block().is_ok())
    assert(buf[0] == 0x66 && buf[1] == 0x93)
}

const NACK_THEN_READ: [u8; 7] = [test.NACK, 0x44, test.R, 0x44, 2, 9, 8]

#[test(i2c = NACK_THEN_READ)]
fn nack_is_an_error<B: I2cBus>(bus: &mut B) {
    var buf: [u8; 2] = [0; 2]
    match bus.read(0x44, &mut buf).block() {
        Ok(_) => assert(false),
        Err(e) => assert(e == I2cError.Nack),
    }
    assert(bus.read(0x44, &mut buf).block().is_ok())
    assert(buf[0] == 9 && buf[1] == 8)
}

#[test]
fn records_transactions() {
    var bus = test.mock_i2c(WRITE_READ)
    let cmd: [u8; 1] = [0xFD]
    var buf: [u8; 2] = [0; 2]
    assert(bus.write(0x44, &cmd).block().is_ok())
    assert(bus.read(0x44, &mut buf).block().is_ok())
    test.finish(&bus)
    assert(bus.at.count == 2 && bus.at.logged == 9)
    for i in 0..9 {
        assert(bus.log[i] == WRITE_READ[i])
    }
}
