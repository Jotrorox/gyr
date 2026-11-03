// mote: check
// Items without pub are private to their module (sensor/, two files).

use sensor
// error@+1: 'secret' is private to module 'sensor'; mark it 'pub' to use it here
use sensor.secret
use sensor.{read, Reading}

fn f() -> u8 {
    let r = read()
    // error@+1: 'sample' is private to module 'sensor'; mark it 'pub' to use it here
    let s = sensor.sample()
    // error@+1: 'OFFSET' is private to module 'sensor'; mark it 'pub' to use it here
    let o: sensor.Reading = Reading { raw: sensor.OFFSET, celsius: 0 }
    0
}
