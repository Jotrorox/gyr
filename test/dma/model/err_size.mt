// mote: sim --target rp2040 --until 2ms
// What the DMA model refuses (docs/sim_rp2.md §13): DATA_SIZE 3, which is
// reserved, stops the run at the trigger.
fn main() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    DMA_CH0_TRANS_COUNT = 1
    DMA_CH0_CTRL_TRIG = dma_ctrl(3, false, false, 0x3F, 0)
}
