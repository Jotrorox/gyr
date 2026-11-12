// mote: check --std ../../../std --target rp2040
// The RP2040 is tier 2 with DMA, two cores and PIO: both packages fit it
// (docs/deps.md §7).
use fast
use soft

fn main() {
    let n = fast.lanes() as u16
    let h = soft.half(n)
}
