// mote: check --std ../../std --target attiny85
// Each pin is claimed once per program. A constant naming a pin claims
// that pin; passing a #[claim] parameter on is not a second claim.
use hal.device.Pin
use hal.devices.attiny85.{PB0, PB1, PB3}

const LED = PB0

#[claim(p)]
fn output(p: Pin) -> u8 { p.bit }

#[claim(p)]
fn blinker(p: Pin) -> u8 { output(p) }

fn main() {
    let led = output(LED)
    let relay = blinker(PB1)
    let button = output(p = PB3)
    // error@+1: PB0 already claimed by `led`
    let again = output(PB0)
}
