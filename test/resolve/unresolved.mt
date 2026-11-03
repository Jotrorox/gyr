// mote: check
// Names that do not resolve, in values, types, patterns, paths and imports.

use sensor
// error@+1: cannot find module 'nosuch' in the project or the standard library
use nosuch
// error@+1: cannot find module 'sensor.deep' in the project or the standard library
use sensor.deep.item
// error@+1: module 'sensor' has no item 'missing'
use sensor.missing

fn f(x: u8) -> u8 {
    // error@+1: 'y' is not defined
    let a = x + y
    // error@+1: 'Celsius' is not defined
    let t: Celsius = 0
    match a {
        // error@+1: 'Nothing' is not defined
        Nothing => 0,
        n => n,
    }
    // error@+1: module 'sensor' has no item 'reed'
    sensor.reed()
    // A failed import is reported once, not again at each use.
    nosuch.go(missing)
    {
        let inner = 1
    }
    // error@+1: 'inner' is not defined
    inner
}

fn g() {
    // A binding is not visible in its own initialiser.
    // error@+1: 'z' is not defined
    let z = z + 1
    // Pattern variables end with their arm.
    if let Some(v) = None { v }
    // error@+1: 'v' is not defined
    v
    // A parameter of another function is not in scope here.
    // error@+1: 'x' is not defined
    x
}
