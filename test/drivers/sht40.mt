// mote: size --driver sht40 --std ../../std
// `mote size --driver sht40` measuring the driver in this program instead
// of its examples (docs/drivers.md §4): at the factory 1 MHz, the driver's
// own code, wherever the compiler copied it, against its [size] budget for
// the attiny85; the bus (hal.usi) and the rest of the image are not its.
use hal.usi
use sht40

fn main() -> never {
    var bus = usi.i2c(PB0, PB2)
    var sensor = sht40.new(&mut bus)
    loop {
        match sensor.read().block() {
            Ok(r) => {
                GPIOR0 = (r.celsius as i16 >> 8) as u8
                GPIOR1 = (r.humidity as i16 >> 8) as u8
            }
            Err(_) => { GPIOR2 = 1 }
        }
    }
}
