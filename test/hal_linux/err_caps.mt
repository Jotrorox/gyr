// mote: check --std ../../std --host linux-aarch64
// The Linux host's capability set (docs/hal_linux.md §1, docs/deps.md §7):
// os, mmu, threads, no exact-timing, no programs. A driver that needs a
// processor timed to the cycle (dht22, a stand-in in this directory that
// requires exact-timing) or a program engine (std's ws2812: programs |
// exact-timing) is refused by name at its use; the SHT40's, which requires
// only hal.I2cBus, is not.
use dht22
use sht40
use ws2812

fn main() {
    let n = dht22.bits()
    let a = sht40.ADDR
}
