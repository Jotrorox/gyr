// mote: sim --target rp2040 --until 2ms
// A transfer whose write address is in no region of the memory map: the
// channel halts with WRITE_ERROR and the run stops, naming the address
// (docs/sim_rp2.md §13).
fn main() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    DMA_CH0_READ_ADDR = 0x20000000
    DMA_CH0_WRITE_ADDR = 0x30000000
    DMA_CH0_TRANS_COUNT = 1
    DMA_CH0_CTRL_TRIG = dma_ctrl(2, true, true, 0x3F, 0)
    while true {}
}
