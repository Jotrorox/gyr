// mote: size --sim
// An I2C master bit-banged with no waits at 16.5 MHz (mote.toml; run by
// fast.run.sim): open drain by hand (DDR set pulls a line low, clear lets
// it go), each edge one or two instructions after the last, much faster
// than standard mode allows. The simulator's bus checks the timing at
// every edge (docs/sim.md §8.8) and reports each kind of violation once.
const SDA: u8 = 0x01
const SCL: u8 = 0x04

fn low(m: u8) { DDRB = DDRB | m }
fn high(m: u8) { DDRB = DDRB & ~m }

fn main() {
    PORTB = 0
    low(SDA)                 // a start
    low(SCL)
    for _ in 0..9 {          // nine clocks, SDA high (the address 0x7f, read)
        high(SDA)
        high(SCL)
        low(SCL)
    }
    high(SCL)                // a repeated start
    low(SDA)
    low(SCL)
    high(SCL)                // and a stop
    high(SDA)
    low(SDA)                 // a start right after it
    high(SDA)
}
