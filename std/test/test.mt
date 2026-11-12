// What `mote test` runs tests with (docs/tools.md §2). A test is a
// function marked #[test]: it passes when it returns, and fails at the
// first assert(c) whose c is false, at any other trap, or when it does
// not return within the cycle limit. mote test builds every test of a
// test directory into one image whose fn main is a harness it writes:
// for the test the simulator selects, it calls begin(), the test, and
// pass(). The verdict is one byte below the reserved ones that the
// simulator reads after the run.
//
// A test may take the bus it talks to, `bus: &mut B` with `B: I2cBus`,
// and name the script of a MockI2c in its attribute; the harness makes
// the mock from the script, passes it, and checks with finish() that
// the test went through all of it:
//
//     const READ: [u8; 13] = [test.W, 0x44, 1, 0xFD,
//                             test.R, 0x44, 6, 0x66, 0x66, 0x93, 0x80, 0x00, 0xA2]
//
//     #[test(i2c = READ)]
//     fn reads<B: I2cBus>(bus: &mut B) { … }

use hal.traits.{I2cBus, I2cError}

// The verdict byte (docs/tools.md §2.2). 0 is a test that never started.
pub const RUNNING: u8 = 1        // begin() was called; the test has not returned
pub const PASSED: u8 = 2         // the test returned
pub const LEFT_OVER: u8 = 0x40   // | n: the test returned after n transactions, script left
pub const MISMATCH: u8 = 0x80    // | n: transaction n (from 0) is not the script's

// The selected test, and the verdict: the image's test block (docs/avr.md
// §7, docs/tools.md §2.2).
#[intrinsic] fn test_case() -> u8
#[intrinsic] fn test_verdict(v: u8)

// The harness's: the verdict is RUNNING, and the test to run.
pub fn begin() -> u8 {
    test_verdict(RUNNING)
    test_case()
}

// The harness's: the test returned.
pub fn pass() { test_verdict(PASSED) }

// The verdict v, then a trap: the test stops here.
fn fail(v: u8) -> never {
    test_verdict(v)
    assert(false)
    loop {}
}

// The steps of a MockI2c script, each a few bytes:
//   W, addr, n, b1 … bn    the test writes these n bytes to addr
//   R, addr, n, b1 … bn    the test reads n bytes from addr and gets these
//   NACK, addr             the next transaction, to addr, is not acknowledged
// write_read is a W step and an R step.
pub const W: u8 = 0x57
pub const R: u8 = 0x52
pub const NACK: u8 = 0x4E

// A scripted I2C bus (doc.pdf: "std.test.MockI2c, a scripted bus that
// records transactions and replays responses"). It implements
// hal.traits.I2cBus; every transaction must be the script's next step,
// or the test fails with MISMATCH | its number. log records what the
// test did, in the script's encoding (as much of it as fits n bytes),
// and at.count the transactions. Only the methods are instances of n;
// the work is done on slices, once.
pub struct MockI2c<n: usize> {
    script: [u8; n],
    pub log: [u8; n],
    pub at: Cursor,
}

// Where a mock is: the next step, the bytes logged, the transactions.
pub struct Cursor {
    pos: usize,
    pub logged: usize,
    pub count: u8,
}

// A mock that replays script.
pub fn mock_i2c<n: usize>(script: [u8; n]) -> MockI2c<n> {
    MockI2c { script: script, log: [0; n], at: Cursor { pos: 0, logged: 0, count: 0 } }
}

// Fails unless the test went through the whole script.
pub fn finish<n: usize>(m: &MockI2c<n>) {
    if m.at.pos != n {
        fail(LEFT_OVER | (m.at.count & 0x3F))
    }
}

pub async fn write<n: usize>(m: &mut MockI2c<n>, addr: u8, data: &[u8]) -> Result<(), I2cError> {
    put_write(&mut m.at, &m.script, &mut m.log, addr, data)
}

pub async fn read<n: usize>(m: &mut MockI2c<n>, addr: u8, buf: &mut [u8]) -> Result<(), I2cError> {
    get_read(&mut m.at, &m.script, &mut m.log, addr, buf)
}

pub async fn write_read<n: usize>(m: &mut MockI2c<n>, addr: u8, data: &[u8], buf: &mut [u8])
    -> Result<(), I2cError> {
    put_write(&mut m.at, &m.script, &mut m.log, addr, data)?
    get_read(&mut m.at, &m.script, &mut m.log, addr, buf)
}

fn put_write(c: &mut Cursor, s: &[u8], log: &mut [u8], addr: u8, data: &[u8])
    -> Result<(), I2cError> {
    if nacked(c, s, log, addr) {
        return Err(I2cError.Nack)
    }
    step(c, s, log, W, addr, data.len())
    for b in data {
        if s[c.pos] != b {
            mismatch(c)
        }
        c.pos = c.pos + 1
        record(c, log, b)
    }
    c.count = c.count + 1
    Ok(())
}

fn get_read(c: &mut Cursor, s: &[u8], log: &mut [u8], addr: u8, buf: &mut [u8])
    -> Result<(), I2cError> {
    if nacked(c, s, log, addr) {
        return Err(I2cError.Nack)
    }
    step(c, s, log, R, addr, buf.len())
    for i in 0..buf.len() {
        buf[i] = s[c.pos]
        c.pos = c.pos + 1
        record(c, log, buf[i])
    }
    c.count = c.count + 1
    Ok(())
}

// A NACK step for addr is next: it is used up and recorded.
fn nacked(c: &mut Cursor, s: &[u8], log: &mut [u8], addr: u8) -> bool {
    if c.pos + 2 > s.len() || s[c.pos] != NACK {
        return false
    }
    if s[c.pos + 1] != addr {
        mismatch(c)
    }
    c.pos = c.pos + 2
    record(c, log, NACK)
    record(c, log, addr)
    c.count = c.count + 1
    true
}

// The next step is kind to addr with len bytes, all in the script.
fn step(c: &mut Cursor, s: &[u8], log: &mut [u8], kind: u8, addr: u8, len: usize) {
    if c.pos + 3 > s.len() || s[c.pos] != kind || s[c.pos + 1] != addr ||
        s[c.pos + 2] as usize != len || c.pos + 3 + len > s.len() {
        mismatch(c)
    }
    c.pos = c.pos + 3
    record(c, log, kind)
    record(c, log, addr)
    record(c, log, len as u8)
}

fn mismatch(c: &Cursor) { fail(MISMATCH | (c.count & 0x7F)) }

fn record(c: &mut Cursor, log: &mut [u8], b: u8) {
    if c.logged < log.len() {
        log[c.logged] = b
        c.logged = c.logged + 1
    }
}
