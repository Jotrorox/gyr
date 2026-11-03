// mote: check
// A name is imported once per file, is not also defined, and is not
// shadowed by a local.

use sensor
use sensor.read
// error@+1: 'read' is imported twice
use sensor.read
use util.clamp
// error@+1: 'clamp' is imported twice
use sensor.{Reading, LIMIT as clamp}
// error@+1: 'util' is imported, but this module also defines 'util'
use sensor.Reading as util

fn util() {}

// error@+1: 'sensor' shadows an imported name; give the local another name
fn f(sensor: u8) -> u8 {
    // error@+1: 'read' shadows an imported name; give the local another name
    let read = 1
    match read {
        // error@+1: 'clamp' shadows an imported name; give the local another name
        clamp => clamp,
    }
}
