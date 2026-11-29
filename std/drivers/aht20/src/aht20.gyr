// The Aosong AHT20 humidity and temperature sensor on I2C, as on the
// common AHT20 + BMP280 breakouts (docs/drivers.md §8). Written against
// hal.traits only, as the SHT40 driver is, so it runs on any bus that
// implements I2cBus: hal.usi's on the ATtiny85, std.test.MockI2c in
// tests:
//
//     use aht20
//     var sensor = aht20.new(&mut bus)
//     await sensor.init()?                       // once: calibrated?
//     let t = await sensor.read_celsius()?       // q<8,8>
//
// A reading is the measurement command 0xAC 0x33 0x00, then reads of seven bytes until the first, the status,
// no longer says busy: the status, 20 bits of humidity, 20 bits of
// temperature and a CRC-8 of the six before it (polynomial 0x31, initial
// value 0xFF, as the SHT40's). The sensor measures for about 80 ms and,
// unlike the SHT40, acknowledges a read meanwhile with its busy bit set,
// so the driver polls: it needs no timer, only the bus. A Tier 0 bus
// completes every transaction at once, so meanwhile the task that reads
// holds the processor (interrupts stay on).

use hal.traits.{I2cBus, I2cError}

// The sensor's address (fixed).
pub const ADDR: u8 = 0x38

// The status byte's bits: measuring, and calibrated.
const BUSY: u8 = 0x80
const CAL: u8 = 0x08

// Reads tried while the sensor measures: each is a start, eight bytes of
// nine clocks and a stop, at least 0.7 ms at 100 kHz, so 255 of them
// outlast its 80 ms twice over.
const TRIES: u8 = 255

// Why a reading failed: the sensor did not acknowledge (it is not there),
// stayed busy for TRIES reads, or the CRC was wrong.
pub enum Error { Nack, Busy, Crc }

// The sensor on its bus, which it borrows.
pub struct Dev<B: I2cBus> { bus: &mut B }

// A temperature and a relative humidity.
pub struct Reading {
    pub celsius: q<8, 8>,
    pub humidity: q<8, 8>,
}

pub fn new<B: I2cBus>(bus: &mut B) -> Dev<B> { Dev { bus: bus } }

// The temperature in degrees Celsius: -50 + 200 x S / 2^20, to 1/256
// degree; above 127.996 (the most a q<8,8> holds) it reads 127.996.
pub async fn read_celsius<B: I2cBus>(d: &mut Dev<B>) -> Result<q<8, 8>, Error> {
    var raw: [u8; 7] = [0; 7]
    measure(d, &mut raw)?
    Ok(celsius(&raw))
}

// The relative humidity in percent: 100 x S / 2^20.
pub async fn read_humidity<B: I2cBus>(d: &mut Dev<B>) -> Result<q<8, 8>, Error> {
    var raw: [u8; 7] = [0; 7]
    measure(d, &mut raw)?
    Ok(humidity(&raw))
}

// Both, from one measurement.
pub async fn read<B: I2cBus>(d: &mut Dev<B>) -> Result<Reading, Error> {
    var raw: [u8; 7] = [0; 7]
    measure(d, &mut raw)?
    Ok(Reading { celsius: celsius(&raw), humidity: humidity(&raw) })
}

// Once, before the first reading: the status, and when it says the
// sensor is not calibrated, the initialisation 0xBE 0x08 0x00 and reads
// of the status until it is no longer busy (about 10 ms). The sensors on
// the breakouts come calibrated, so this is one read.
pub async fn init<B: I2cBus>(d: &mut Dev<B>) -> Result<(), Error> { calibrate(d) }

fn calibrate<B: I2cBus>(d: &mut Dev<B>) -> Result<(), Error> {
    var status: [u8; 1] = [0]
    if d.bus.read(ADDR, &mut status).block().is_err() {
        return Err(Error.Nack)
    }
    if status[0] & CAL != 0 {
        return Ok(())
    }
    let cmd: [u8; 3] = [0xBE, 0x08, 0x00]
    if d.bus.write(ADDR, &cmd).block().is_err() {
        return Err(Error.Nack)
    }
    var left = TRIES
    loop {
        if d.bus.read(ADDR, &mut status).block().is_err() {
            return Err(Error.Nack)
        }
        if status[0] & BUSY == 0 {
            return Ok(())
        }
        left -%= 1
        if left == 0 {
            return Err(Error.Busy)
        }
    }
}

// The command, then reads until the status says done; the CRC checked.
fn measure<B: I2cBus>(d: &mut Dev<B>, raw: &mut [u8; 7]) -> Result<(), Error> {
    let cmd: [u8; 3] = [0xAC, 0x33, 0x00]
    if d.bus.write(ADDR, &cmd).block().is_err() {
        return Err(Error.Nack)
    }
    var left = TRIES
    loop {
        if d.bus.read(ADDR, raw).block().is_err() {
            return Err(Error.Nack)
        }
        if raw[0] & BUSY == 0 {
            break
        }
        left -%= 1
        if left == 0 {
            return Err(Error.Busy)
        }
    }
    if crc8(raw) != raw[6] {
        return Err(Error.Crc)
    }
    Ok(())
}

// The sensor's CRC-8 of the first six bytes: polynomial 0x31, initial
// value 0xFF.
pub fn crc8(raw: &[u8; 7]) -> u8 {
    var c: u8 = 0xFF
    for i in 0..6 {
        c = c ^ raw[i]
        for k in 0..8 {
            if c & 0x80 != 0 {
                c = (c << 1) ^ 0x31
            } else {
                c = c << 1
            }
        }
    }
    c
}

// 256 x (-50 + 200 x s / 2^20) = 25 x s / 512 - 12800, rounded.
fn celsius(raw: &[u8; 7]) -> q<8, 8> {
    let s = ((raw[3] & 0x0F) as u32) << 16 | (raw[4] as u32) << 8 | raw[5] as u32
    let v = (25 * s + 256) >> 9
    if v >= 12800 + 32767 {
        return 32767 as i16 as q<8, 8>
    }
    (v as i32 - 12800) as i16 as q<8, 8>
}

// 256 x 100 x s / 2^20 = 25 x s / 1024, rounded, held to 100 %.
fn humidity(raw: &[u8; 7]) -> q<8, 8> {
    let s = (raw[1] as u32) << 12 | (raw[2] as u32) << 4 | (raw[3] >> 4) as u32
    let v = (25 * s + 512) >> 10
    if v >= 25600 {
        return 25600 as i16 as q<8, 8>
    }
    v as i16 as q<8, 8>
}
