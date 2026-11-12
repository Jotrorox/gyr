// std.crc16 under `mote test` (docs/tools.md §2): the catalogue's check
// values for "123456789", and the property a receiver uses: the CRC of
// data and its CRC, big-endian, is 0.
use std.crc16

const CCITT: [u16; 256] in flash = comptime crc16.build_table(0x1021)
const CHECK: [u8; 9] = "123456789"

#[test]
fn ccitt_false_check_value() {
    assert(crc16.compute(&CCITT, 0xFFFF, &CHECK) == 0x29B1)
}

#[test]
fn xmodem_check_value() {
    assert(crc16.compute(&CCITT, 0, &CHECK) == 0x31C3)
}

#[test]
fn empty_data_is_init() {
    let none: [u8; 0] = []
    assert(crc16.compute(&CCITT, 0xFFFF, &none) == 0xFFFF)
}

#[test]
fn crc_appended_checks_to_zero() {
    let crc = crc16.compute(&CCITT, 0xFFFF, &CHECK)
    var all: [u8; 11] = [0; 11]
    for i in 0..9 {
        all[i] = CHECK[i]
    }
    all[9] = (crc >> 8) as u8
    all[10] = crc as u8
    assert(crc16.compute(&CCITT, 0xFFFF, &all) == 0)
}

#[test]
fn table_matches_bitwise() {
    assert(CCITT[0] == 0 && CCITT[1] == 0x1021 && CCITT[255] == 0x1EF0)
}
