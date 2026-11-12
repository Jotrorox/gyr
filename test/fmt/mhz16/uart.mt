// mote: timing --sim
// hal.uart's transmitter at the Digispark's 16.5 MHz, which mote.toml
// configures, and 115200 baud: a bit is round(16 500 000 / 115200) = 143
// cycles (0.16 % fast). uart.run.sim checks the edges of 'U' cycle by
// cycle and decodes the bytes; this case prints the transmitter's exact
// cycles, now at 16.5 MHz.
use hal.uart

fn main() {
    var tx = uart.soft_tx(PB2, baud = 115200)
    tx.write(b'U').block()
    tx.write(b'\n').block()
    tx.leak()
}
