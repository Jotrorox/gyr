// mote: check --host macos-aarch64
// mote test on a host (docs/tools.md §2.8), run by run.sh beside this
// file natively or in a container (a golden case only as `check`, since
// the image runs only where its host does): every verdict of
// ../verdicts.mt, each test a process of its own. A pass; a failed assert
// at its line; a trap at the line of the check (the overflow is in add,
// called from the test); a hang stopped at run.sh's --until 2s of
// wall-clock time; the three ways a MockI2c script fails, whose verdict
// byte the trap's test line carries out of the process. The tests after
// the trap and the hang still run.
use std.test
use hal.traits.{I2cBus, I2cError}

fn add(a: u8, b: u8) -> u8 {
    a + b
}

#[test]
fn adds() {
    assert(add(2, 3) == 5)
}

#[test]
fn asserts() {
    assert(add(2, 3) == 6)
}

static var big: u8 = 200

#[test]
fn overflows() {
    assert(add(big, big) > 0)
}

#[test]
fn hangs() {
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
fn leaves_steps<B: I2cBus>(bus: &mut B) {
    assert(sense(bus) == Ok(0x1234))
}

const OTHER: [u8; 4] = [test.W, 0x45, 1, 0xFD]

#[test(i2c = OTHER)]
fn wrong_address<B: I2cBus>(bus: &mut B) {
    let _ = sense(bus)
}

const NACKED: [u8; 2] = [test.NACK, 0x44]

#[test(i2c = NACKED)]
fn nack<B: I2cBus>(bus: &mut B) {
    assert(sense(bus) == Err(I2cError.Nack))
}

// A pool link is its slot number, one byte (test/host/pool_link.mt): the
// AArch64 backend once stored it as eight, over the pool's len.
struct Item { v: u8, next: ?&<u8 in items> Item }
static items: Pool(Item, 4) = Pool.new()

#[test]
fn pool_links() {
    let a = items.push(Item { v: 1 })
    let b = items.push(Item { v: 2 })
    items[a].next = Some(b)
    assert(items.len == 2)
    if let Some(n) = items[a].next { assert(n.v == 2) } else { assert(false) }
}
