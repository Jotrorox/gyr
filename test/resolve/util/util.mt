// mote: check
// Imports the module that imports it: cycles between modules are fine.

use sensor

pub fn clamp(x: i16, hi: i16) -> i16 { if x > hi { hi } else { x } }

pub fn hot() -> bool { sensor.read().celsius > sensor.LIMIT }
