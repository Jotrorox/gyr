// hal.dma on a part without DMA (docs/dma.md §7): the module has no code
// for it, and the front end refuses a program that uses it on a part
// whose CAPS has no `dma`, naming the capability, before anything is
// resolved. The Cortex-M parts' DMA is dma.arm.mt.

pub const REQUIRES: Str = "dma"
