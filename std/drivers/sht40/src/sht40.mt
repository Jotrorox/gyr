// The Sensirion SHT40 humidity and temperature sensor on I2C (doc.pdf:
// "the SHT40 driver requires only hal.I2cBus and runs unchanged on a
// Raspberry Pi"). Written against hal.traits only, so it runs on any bus
// that implements I2cBus: hal.usi's on the ATtiny85, std.test.MockI2c in
// tests (docs/drivers.md §3):
//
//     use sht40
//     var sensor = sht40.new(&mut bus)
//     let t = await sensor.read_celsius()?       // q<8,8>
//
// A reading is one measurement at high repeatability: the command 0xFD,
// then six bytes, the temperature's word and its CRC-8, the humidity's
// word and its CRC-8 (polynomial 0x31, initial value 0xFF). The sensor
// measures for up to 8.3 ms and does not acknowledge a read before it is
// done, so the driver reads until it does: it needs no timer, only the
// bus. A Tier 0 bus completes every transaction at once, so meanwhile the
// task that reads holds the processor (interrupts stay on).

use hal.traits.{I2cBus, I2cError}

// The sensor's address (the SHT40-AD1B; the -BD1B is at 0x45).
pub const ADDR: u8 = 0x44

// Measure temperature and humidity, high repeatability.
const MEASURE: u8 = 0xFD

// Reads tried while the sensor measures: each is a start, nine clocks and
// a stop, at least 100 us at 100 kHz, so 255 of them outlast its 8.3 ms
// three times over.
const TRIES: u8 = 255

// Why a reading failed: the sensor did not acknowledge the command (it is
// not there) or did not finish within TRIES reads; or a word's CRC was
// wrong.
pub enum Error { Nack, Crc }

// The sensor on its bus, which it borrows.
pub struct Dev<B: I2cBus> { bus: &mut B }

// A temperature and a relative humidity.
pub struct Reading {
    pub celsius: q<8, 8>,
    pub humidity: q<8, 8>,
}

pub fn new<B: I2cBus>(bus: &mut B) -> Dev<B> { Dev { bus: bus } }

// The temperature in degrees Celsius: -45 + 175 x S / 65535, to 1/256
// degree; above 127.996 (the most a q<8,8> holds) it reads 127.996.
pub async fn read_celsius<B: I2cBus>(d: &mut Dev<B>) -> Result<q<8, 8>, Error> {
    var raw: [u8; 6] = [0; 6]
    measure(d, &mut raw)?
    Ok(celsius(word(&raw, 0)?))
}

// The relative humidity in percent: -6 + 125 x S / 65535, held to 0 ..
// 100 as the datasheet says.
pub async fn read_humidity<B: I2cBus>(d: &mut Dev<B>) -> Result<q<8, 8>, Error> {
    var raw: [u8; 6] = [0; 6]
    measure(d, &mut raw)?
    Ok(humidity(word(&raw, 3)?))
}

// Both, from one measurement.
pub async fn read<B: I2cBus>(d: &mut Dev<B>) -> Result<Reading, Error> {
    var raw: [u8; 6] = [0; 6]
    measure(d, &mut raw)?
    Ok(Reading { celsius: celsius(word(&raw, 0)?), humidity: humidity(word(&raw, 3)?) })
}

// The command, then reads until the sensor acknowledges one.
fn measure<B: I2cBus>(d: &mut Dev<B>, raw: &mut [u8; 6]) -> Result<(), Error> {
    let cmd: [u8; 1] = [MEASURE]
    if d.bus.write(ADDR, &cmd).block().is_err() {
        return Err(Error.Nack)
    }
    var left = TRIES
    while d.bus.read(ADDR, raw).block().is_err() {
        left -%= 1
        if left == 0 {
            return Err(Error.Nack)
        }
    }
    Ok(())
}

// The word at raw[i], raw[i + 1], checked against its CRC at raw[i + 2].
fn word(raw: &[u8; 6], i: usize) -> Result<u16, Error> {
    if crc8(raw[i], raw[i + 1]) != raw[i + 2] {
        return Err(Error.Crc)
    }
    Ok((raw[i] as u16) << 8 | raw[i + 1] as u16)
}

// The sensor's CRC-8 of two bytes: polynomial 0x31, initial value 0xFF.
pub fn crc8(a: u8, b: u8) -> u8 {
    var c: u8 = 0xFF ^ a
    for k in 0..16 {
        if k == 8 {
            c = c ^ b
        }
        if c & 0x80 != 0 {
            c = (c << 1) ^ 0x31
        } else {
            c = c << 1
        }
    }
    c
}

// 256 x (-45 + 175 x s / 65535): 175 x s / 256 - 11520, the division by
// 65536 instead of 65535 off by less than 1/256 degree.
fn celsius(s: u16) -> q<8, 8> {
    let v = (175 * (s as u32) + 128) >> 8
    if v >= 11520 + 32767 {
        return 32767 as i16 as q<8, 8>
    }
    (v as i32 - 11520) as i16 as q<8, 8>
}

// 256 x (-6 + 125 x s / 65535), held to 0 .. 100.
fn humidity(s: u16) -> q<8, 8> {
    let v = (125 * (s as u32) + 128) >> 8
    if v <= 1536 {
        return 0 as i16 as q<8, 8>
    }
    if v >= 1536 + 25600 {
        return 25600 as i16 as q<8, 8>
    }
    (v - 1536) as i16 as q<8, 8>
}
