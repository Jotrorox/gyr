// mote: ir --after lower --std ../../std --verify
// Constants and `in flash` statics live in flash: reads are load.flash and
// memcpy.flash, so the backend emits lpm without guessing. A &[u8]
// parameter is space-generic: crc16.compute gets one instance for ram
// data and one for flash data. Constants are never re-evaluated: a scalar
// one is an immediate, an aggregate one a flash static with its value.
use crc16

const CRC_TABLE: [u16; 256] in flash = comptime crc16.build_table(0x1021)
const GAIN: u8 = 3
const STEPS: [u8; 4] = [1, 2, 4, 8]
static GREETING: [u8; 5] in flash = "hello"
static CAL: u16 in eeprom = 0x1234
static var last: u16 = 0

fn checksum(data: &[u8]) -> u16 { crc16.compute(&CRC_TABLE, 0xFFFF, data) }
fn check_greeting() -> u16 { crc16.compute(&CRC_TABLE, 0, &GREETING) }
fn step(i: usize) -> u8 { STEPS[i] *% GAIN }
fn first_letter() -> u8 { GREETING[0] }
fn copy_steps() -> [u8; 4] { STEPS }
fn calibrated(x: u16) -> u16 {
    last = x +% CAL
    last
}
