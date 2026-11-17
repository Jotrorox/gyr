// The simulator's network device on the RP2350 (docs/sim_net.md §6), for
// both core sections. No silicon has it: SIM_BLOCKS are blocks the
// simulator adds to the part's machine (docs/manifest.md §30), here the
// model netdev, which hands the frames a program sends to a host (a
// program on a descriptor, or a Linux TAP interface: mote sim --net) and
// the host's frames to the program. hal.netdev is its driver. On a board
// the address is unmapped and an access a bus fault.
//
// 0x5FFF0000 is unmapped on the RP2350 and outside ATOMIC's aliases; the
// interrupt is SPARE_IRQ_5 (51), which no block of the part raises and
// neither executor level of EXECUTORS (SPARE_IRQ_0, SPARE_IRQ_1) uses.

use hal.device.{Block, Param}

pub const SIM_BLOCKS: [Block; 1] = [
    Block { model: "netdev", name: "NET", base: 0x5FFF0000, size: 0x1000, cost: 2, wait: 1, params: [Param { key: "irq", value: 51 }] },
]

// Its registers (docs/sim_net.md §2), words only.
pub reg NET_ID @0x5FFF0000 : u32 access ro
pub reg NET_CTRL @0x5FFF0004 : bits(u32) { rxie: 1, _: 31 }
pub reg NET_STATUS @0x5FFF0008 : bits(u32) { rxavail: 1, _: 7, frames: 8, _: 16 } access ro
pub reg NET_RXLEN @0x5FFF000C : u32 access ro
pub reg NET_RXDATA @0x5FFF0010 : u32 access ro
pub reg NET_RXNEXT @0x5FFF0014 : u32 access wo
pub reg NET_TXLEN @0x5FFF0018 : u32 access wo
pub reg NET_TXDATA @0x5FFF001C : u32 access wo
pub reg NET_TXSEND @0x5FFF0020 : u32 access wo
pub reg NET_DROPS @0x5FFF0024 : u32 access ro
pub reg NET_MACLO @0x5FFF0028 : u32 access ro
pub reg NET_MACHI @0x5FFF002C : u32 access ro

// Its interrupt at the NVIC (hal.netdev): SPARE_IRQ_5 is 51, bit 19 of the
// second word; the Hazard3 cores see the store through IRQ_ENABLES.
pub fn net_irq_on() {
    NVIC_ISER1.spare_irq_5 = 1
}
