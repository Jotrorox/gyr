// mote: check
// Public items and fields of another module.
use sensor
fn f() -> i16 { sensor.read().celsius }
