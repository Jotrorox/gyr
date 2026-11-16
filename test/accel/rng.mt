// mote: check --target rp2350
// Rng in the simulator (docs/accel.md §9): seven numbers from rng.next,
// the top byte of each out on GPIO0. On the RP2350 they are the TRNG's
// (rng.run.sim: the model's sequence from the script's seed, docs/sim_rp2.md
// §14.2), two samples of six words, each handed out last word first; on
// the RP2040 they are the software generator's, seed 0 (rp2040_rng.run.sim).
use hal.uart
use std.crypto.rng

async fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    for _ in 0..7 {
        let x = await rng.next()
        await tx.write((x >> 24) as u8)
    }
    tx.leak()
}
