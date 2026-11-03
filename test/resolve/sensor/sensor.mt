// mote: check calib.mt
// One module, two files: sensor.mt and calib.mt share a namespace, and
// each uses names the other declares.

pub struct Reading { pub raw: u16, pub celsius: i16 }

pub fn read() -> Reading {
    let raw = sample()
    Reading { raw: raw, celsius: to_celsius(raw) }
}

fn sample() -> u16 { OFFSET as u16 }

pub const LIMIT: i16 = 85
