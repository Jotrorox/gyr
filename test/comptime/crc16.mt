// mote: check --comptime --std ../../std
// Phase 1 gate: the CRC-16 table built at compile time. test_comptime
// compares its bytes with a table computed in C; CHECK is the published
// CRC-16/CCITT-FALSE check value of "123456789", 0x29B1 = 10673.
use crc16

const CRC_TABLE: [u16; 256] in flash = comptime crc16.build_table(0x1021)
const CHECK: u16 = comptime crc16.compute(&CRC_TABLE, 0xFFFF, "123456789")
const XMODEM: u16 = comptime crc16.compute(&CRC_TABLE, 0, "123456789")

fn checksum(data: &[u8]) -> u16 {
    crc16.compute(&CRC_TABLE, 0xFFFF, data)
}
