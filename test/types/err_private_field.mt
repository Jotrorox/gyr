// mote: check
use sensor
fn f() -> u16 {
    let r = sensor.read()
    // error@+1: field 'raw' of Reading is private to module 'sensor'
    r.raw
}
