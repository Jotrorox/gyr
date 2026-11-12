// mote: timing --sim --target attiny85
// hal.uart's transmitter at the factory 1 MHz and 9600 baud: a bit is
// round(1 000 000 / 9600) = 104 cycles (0.16 % slow). uart.run.sim checks
// the edges of 'U' (0x55: every bit flips the line) cycle by cycle and
// decodes the bytes; this case prints the transmitter's exact cycles.
use hal.uart

fn main() {
    var tx = uart.soft_tx(PB2, baud = 9600)
    tx.write(b'U').block()
    tx.write(b'\n').block()
    tx.leak()
}
