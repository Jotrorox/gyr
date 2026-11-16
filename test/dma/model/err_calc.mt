// mote: sim --target rp2040 --until 2ms
// A reserved CALC (5) in SNIFF_CTRL stops the run when the sniffed
// channel is triggered (docs/sim_rp2.md §13.4).
fn main() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    DMA_SNIFF_CTRL = 1 | 5 << 5
    DMA_CH0_TRANS_COUNT = 1
    DMA_CH0_CTRL_TRIG = dma_ctrl(0, false, false, 0x3F, 0) | DMA_SNIFF_EN
}
