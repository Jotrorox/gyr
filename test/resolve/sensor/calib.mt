// mote: check sensor.mt
// The second file of module sensor.

use util.clamp

fn to_celsius(raw: u16) -> i16 { clamp(raw as i16 - OFFSET, LIMIT) }

const OFFSET: i16 = 273

fn secret() -> u8 { 42 }
