// mote: sim --target rp2040 --until 2ms
// The CRC sniffer is not modelled: a store to SNIFF_CTRL stops the run
// (docs/sim_rp2.md §13).
fn main() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    DMA_SNIFF_CTRL = 1
}
