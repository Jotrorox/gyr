// mote: check --std ../../std --target attiny85
// hal.usi's I2C master claims both of its pins (#[claim(sda, scl)]), which
// must be the USI's, SDA then SCL, as the manifest's USI table says
// (docs/drivers.md §2): PB0 and PB2 on the ATtiny85.
use hal.{uart, usi}

fn main() -> never {
    var log = uart.soft_tx(PB2, baud = 9600)
    // error@+1: PB2 already claimed by `log`
    var bus = usi.i2c(PB0, PB2)
    // error@+1: the USI's SDA is PB0 on the attiny85 // error@+1: the USI's SCL is PB2 on the attiny85
    var other = usi.i2c(PB1, PB3)
    loop {}
}
