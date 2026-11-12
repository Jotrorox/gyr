// hal.dma.mem on a part without DMA (docs/dma.md §7): refused before
// anything is resolved, naming the capability. The Cortex-M parts' copy
// is mem.arm.mt.

pub const REQUIRES: Str = "dma"
