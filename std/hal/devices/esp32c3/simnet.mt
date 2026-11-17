// The simulator's network device on the ESP32-C3 (docs/sim_net.md §6, §8).
// No silicon has it: SIM_BLOCKS are blocks the simulator adds to the
// part's machine (docs/manifest.md §30), here the model netdev, which
// hands the frames a program sends to a host (a program on a descriptor,
// or a Linux TAP interface: mote sim --net) and the host's frames to the
// program. hal.netdev is its driver. On a board the address is unmapped
// and an access a bus fault.
//
// 0x60080000 is reserved on the C3 (TRM "System and Memory": nothing
// between the APB peripherals' 0x60044000 and SYSTEM's 0x600C0000). The
// matrix has 62 sources, all named, and none spare, so the block raises
// FROM_CPU_INTR3 (source 53), a software interrupt only a program raises
// through SYSTEM, which the simulator's register file never does and no
// network program uses.

use hal.device.{Block, Param}

pub const SIM_BLOCKS: [Block; 1] = [
    Block { model: "netdev", name: "NET", base: 0x60080000, size: 0x1000, cost: 1, wait: 0, params: [Param { key: "irq", value: 53 }] },
]

// Its registers (docs/sim_net.md §2), words only.
pub reg NET_ID @0x60080000 : u32 access ro
pub reg NET_CTRL @0x60080004 : bits(u32) { rxie: 1, _: 31 }
pub reg NET_STATUS @0x60080008 : bits(u32) { rxavail: 1, _: 7, frames: 8, _: 16 } access ro
pub reg NET_RXLEN @0x6008000C : u32 access ro
pub reg NET_RXDATA @0x60080010 : u32 access ro
pub reg NET_RXNEXT @0x60080014 : u32 access wo
pub reg NET_TXLEN @0x60080018 : u32 access wo
pub reg NET_TXDATA @0x6008001C : u32 access wo
pub reg NET_TXSEND @0x60080020 : u32 access wo
pub reg NET_DROPS @0x60080024 : u32 access ro
pub reg NET_MACLO @0x60080028 : u32 access ro
pub reg NET_MACHI @0x6008002C : u32 access ro

// Its interrupt (hal.netdev): the startup routes every bound source to a
// CPU line of its own (IRQ_MATRIX, docs/rv32.md §4.1), so the block's own
// enable, CTRL.rxie, is all there is to write.
pub fn net_irq_on() {}
