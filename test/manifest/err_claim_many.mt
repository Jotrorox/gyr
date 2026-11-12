// mote: check --std ../../std --target attiny85
// #[claim(a, b, ...)] claims each pin it names (at most four); each must
// be a parameter of type hal.device.Pin.
use hal.device.Pin
use hal.devices.attiny85.{PB0, PB1, PB3, PB4, PB5}

#[claim(a, b)]
fn pair(a: Pin, b: Pin) -> u8 { a.bit + b.bit }

// error@+1: #[claim] names the parameters that take the pins, as in #[claim(pin)] (at most 4)
#[claim]
fn none(a: Pin) -> u8 { a.bit }

// error@+1: #[claim] names the parameters that take the pins, as in #[claim(pin)] (at most 4)
#[claim(a, b, c, d, e)]
fn five(a: Pin, b: Pin, c: Pin, d: Pin, e: Pin) -> u8 { a.bit }

#[claim(1)] // error@+0: #[claim] names the parameters that take the pins, as in #[claim(pin)]
fn number(a: Pin) -> u8 { a.bit }

#[claim(q)] // error@+0: 'other' has no parameter 'q' to claim
fn other(a: Pin) -> u8 { a.bit }

#[claim(n)] // error@+0: #[claim(n)] needs a parameter of type hal.device.Pin, hal.device.DmaChannel or a &mut that a static is given to, but 'n' is u8
fn byte(n: u8) -> u8 { n }

fn main() {
    let two = pair(PB0, PB1)
    // error@+1: PB1 already claimed by `two`
    let again = pair(PB3, PB1)
    let four = pair(b = PB4, a = PB5)
}
