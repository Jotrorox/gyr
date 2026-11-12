// mote: test --until 20ms
// Every verdict mote test gives (docs/tools.md §2.4): a pass, a failed
// assert at its line, a trap at the line of the check (the overflow is in
// add, called from the test), a hang cut off by the cycle limit (--until),
// and the three ways a MockI2c script fails: a transaction that is not the
// script's next step, steps left when the test returns, a NACK step.
// Each test runs from reset on its own: the trap and the hang do not stop
// the tests after them.
use std.test
use hal.traits.{I2cBus, I2cError}

fn add(a: u8, b: u8) -> u8 {
    a + b // error@+0: trap overflow in test overflows
}

#[test]
fn adds() {
    assert(add(2, 3) == 5)
}

#[test]
fn asserts() {
    assert(add(2, 3) == 6) // error@+0: assertion failed in test asserts
}

static var big: u8 = 200

#[test]
fn overflows() {
    assert(add(big, big) > 0)
}

#[test]
fn hangs() { // error@+0: test hangs: no verdict in 20000 cycles (20 ms): a hang, or give it more with --until
    loop {}
}

fn sense<B: I2cBus>(bus: &mut B) -> Result<u16, I2cError> {
    let cmd: [u8; 1] = [0xFD]
    var buf: [u8; 2] = [0; 2]
    bus.write(0x44, &cmd).block()?
    bus.read(0x44, &mut buf).block()?
    Ok((buf[0] as u16) << 8 | buf[1] as u16)
}

const READ: [u8; 9] = [test.W, 0x44, 1, 0xFD, test.R, 0x44, 2, 0x12, 0x34]

#[test(i2c = READ)]
fn reads<B: I2cBus>(bus: &mut B) {
    assert(sense(bus) == Ok(0x1234))
}

const LONGER: [u8; 13] = [test.W, 0x44, 1, 0xFD, test.R, 0x44, 2, 0x12, 0x34, test.W, 0x44, 1, 0xFD]

#[test(i2c = LONGER)]
fn leaves_steps<B: I2cBus>(bus: &mut B) { // error@+0: test leaves_steps: MockI2c: the test returned after 2 transactions, with steps of the script left
    assert(sense(bus) == Ok(0x1234))
}

const OTHER: [u8; 4] = [test.W, 0x45, 1, 0xFD]

#[test(i2c = OTHER)]
fn wrong_address<B: I2cBus>(bus: &mut B) { // error@+0: test wrong_address: MockI2c: transaction 1 is not the script's next step
    let _ = sense(bus)
}

const NACKED: [u8; 2] = [test.NACK, 0x44]

#[test(i2c = NACKED)]
fn nack<B: I2cBus>(bus: &mut B) {
    assert(sense(bus) == Err(I2cError.Nack))
}
