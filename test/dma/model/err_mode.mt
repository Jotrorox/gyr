// mote: sim --target rp2350 --until 2ms
// The RP2350's TRANS_COUNT modes other than 0 (a normal transfer) are not
// modelled: TRIGGER_SELF stops the run (docs/sim_rp2.md §13).
fn main() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    DMA_CH0_TRANS_COUNT = 0x10000004
}
