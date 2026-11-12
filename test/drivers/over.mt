// mote: size --driver tiny --target attiny85
// A driver over its budget (docs/drivers.md §4): the error is at its
// budget in mote.toml and mote size exits 1; --target measures one part
// of the [size] table.
use hal.usi
use tiny

fn main() -> never {
    var bus = usi.i2c(PB0, PB2)
    loop {
        GPIOR0 = tiny.get(&mut bus)
    }
}
