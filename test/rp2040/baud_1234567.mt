// mote: size
// UART0 at 1234567 baud, decoded on its pin (docs/sim_rp2.md §8, docs/sim.md
// §9.7): a rate no divisor gives: 6 + 21/64 on the RP2040, a bit of 101.25 cycles (1234568 baud); the decoder's bit is 101.2501 cycles, and both round each edge and each sample down to a cycle.
// Sixteen bytes with every bit both ways, runs of equal bits of every
// length and single bits alone, four times; between two writes the core
// reads all over a table in flash, so most of these instructions miss the
// XIP cache and last about fifty cycles, longer than a bit at the higher
// rates. A bit's edge is on the pin at its own cycle whatever the core
// runs, and a frame's bits are counted from its start bit on the pin: the
// script's decoder reads every byte at every rate (baud_115200.mt,
// baud_1m.mt, baud_1234567.mt and baud_3m.mt differ in the rate alone).
use hal.{gpio, uart}

const PATTERN: [u8; 16] = [
    0x00, 0xff, 0x55, 0xaa, 0x01, 0x80, 0x7f, 0xfe, 0x0f, 0xf0, 0x33, 0xcc, 0x5a, 0xa5, 0x81, 0x7e,
]
const TABLE: [u8; 16384] = [3; 16384]

static var sum: u32 = 0

fn main() -> never {
    var tx = uart.tx(GPIO0, baud = 1234567)
    var at: usize = 0
    for k in 0..4 {
        for b in PATTERN {
            tx.write(b).block()
            for j in 0..5 {
                at = (at + 4099) % 16384
                sum = sum +% TABLE[at] as u32
            }
        }
    }
    loop {}
}
