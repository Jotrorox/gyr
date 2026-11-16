// std.math.crc32: CRC-32 as IEEE 802.3, zip and PNG use it (the reflected
// polynomial 0xEDB88320, initial value and final xor 0xFFFFFFFF; the check
// value of "123456789" is 0xCBF43926), the accelerated trait Crc32 and its
// software implementation (docs/accel.md §3.3).
//
//     use std.math.crc32
//     let tag = await crc32.of(&frame)
//
// of() is what the compiler resolves: on a part whose manifest lists an
// engine for "crc32" (the RP2040's and the RP2350's DMA sniffer) its calls
// reach that engine's of() in hal.accel; elsewhere, and with `[accel]
// crc32 = "software"` in mote.toml, the one below, a lookup in a table of
// 256 words in flash built by the comptime interpreter, which completes
// before its first poll returns.

// The accelerated trait this module holds (docs/accel.md §2).
pub const ACCEL: Str = "crc32"

// What a driver generic over the implementation is written against.
pub trait Crc32 {
    async fn checksum(&mut self, data: &[u8]) -> u32
}

// The lookup table: entry i is the CRC of the byte i, least significant
// bit first, without the initial value or the final xor.
pub fn build_table() -> [u32; 256] {
    var table: [u32; 256] = [0; 256]
    for i in 0..256 {
        var crc: u32 = i as u32
        for _ in 0..8 {
            if crc & 1 != 0 {
                crc = (crc >> 1) ^ 0xEDB88320
            } else {
                crc = crc >> 1
            }
        }
        table[i] = crc
    }
    table
}

const TABLE: [u32; 256] in flash = comptime build_table()

// data through the CRC whose register is crc (no initial value and no
// final xor: update(0xFFFFFFFF, x) ^ 0xFFFFFFFF is the CRC of x, and a
// message may be passed in pieces).
pub fn update(crc: u32, data: &[u8]) -> u32 {
    var c = crc
    for b in data {
        c = (c >> 8) ^ TABLE[((c as u8) ^ b) as usize]
    }
    c
}

// The software implementation as a value, for code generic over Crc32.
pub struct Soft {
    z: u8,
}

pub fn new() -> Soft { Soft { z: 0 } }

// The trait's method on Soft: completes before its first poll returns.
pub async fn checksum(s: &mut Soft, data: &[u8]) -> u32 { update(0xFFFFFFFF, data) ^ 0xFFFFFFFF }

// The CRC-32 of data: the call the compiler resolves (docs/accel.md §2).
#[accel]
pub async fn of(data: &[u8]) -> u32 { update(0xFFFFFFFF, data) ^ 0xFFFFFFFF }
