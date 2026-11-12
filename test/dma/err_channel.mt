// mote: check --target rp2040
// A DMA channel claimed twice (docs/dma.md §3): channels are claimed once
// per program, as pins are.
use hal.dma

fn main() {
    let tx_ch = dma.channel(DMA3)
    let rx_ch = dma.channel(DMA3) // error@+0: DMA3 already claimed by `tx_ch`
    tx_ch.leak()
    rx_ch.leak()
}
