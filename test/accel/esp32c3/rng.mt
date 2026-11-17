// mote: check
// Rng on the ESP32-C3 in the simulator (docs/accel.md §4.6, §9): seven
// numbers from rng.next, the top byte of each out on UART0's GPIO21. On
// the C3 they are the RNG's (rng.run.sim: each the xor of 16 reads of
// RNG_DATA, the model's sequence from the script's seed, docs/sim_esp.md
// §13.3); with [accel] rng = "software" the software generator's, seed 0
// (soft/).
use hal.uart
use std.crypto.rng

fn main() -> never {
    var tx = uart.tx(GPIO21, baud = 115200)
    for _ in 0..7 {
        let x = rng.next().block()
        tx.write((x >> 24) as u8).block()
    }
    loop {}
}
