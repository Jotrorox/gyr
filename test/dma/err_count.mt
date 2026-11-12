// mote: check
// A made-up Cortex-M part whose channels make at most four transfers
// (docs/dma.md §6): a buffer of eight is refused at its claim.
use hal.device.{Arch, Cortex, Device, Io, Memory, Region}
use hal.traits.dma_buffer

pub const DEVICE: Device = Device {
    name: "dmatiny",
    arch: Arch.ArmV6m,
    osc: 8.mhz(),
    clock: 48.mhz(),
    signature: [0, 0, 0],
    flash: Memory { start: 0x10000000, size: 0x10000, page: 256 },
    sram: Memory { start: 0x20000000, size: 0x1000, page: 0 },
    eeprom: Memory { start: 0, size: 0, page: 0 },
    io: Io { base: 0x40000000, bit_end: 0x40000000, end: 0x50000000 },
    reserved: 0,
}

pub const VECTORS: [Str; 16] = ["RESET", "NMI", "HARDFAULT", "", "", "", "", "", "", "", "SVCALL", "", "", "PENDSV", "SYSTICK", "IRQ0"]

pub const CORTEX: Cortex = Cortex {
    prio_bits: 2,
    irqs: 1,
    vectors: 0x10000100,
    stacks: [0x20001000],
    systick_ref: 0.hz(),
    cpuid: 0,
    launch: "",
}

pub const MEMORY: [Region; 2] = [
    Region { name: "flash", start: 0x10000000, size: 0x10000, access: "rx", cost: 2, wait: 0, miss: 0, line: 0 },
    Region { name: "sram", start: 0x20000000, size: 0x1000, access: "rwx", cost: 2, wait: 0, miss: 0, line: 0 },
]

pub const DMA_COUNT_MAX: u32 = 4

static var SHORT: [u8; 4] = [0; 4]
static var LONG: [u8; 8] = [0; 8]

fn main() -> never {
    let a = dma_buffer(&mut SHORT)
    let b = dma_buffer(&mut LONG) // error@+0: static 'LONG' has 8 elements, more than the 4 transfers one DMA channel makes (DMA_COUNT_MAX)
    a.leak()
    b.leak()
    loop {}
}
