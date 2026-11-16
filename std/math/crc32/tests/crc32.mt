// std.math.crc32 under `mote test` (docs/accel.md §9): the check value of
// CRC-32 (IEEE 802.3), "123456789" → 0xCBF43926, by of(), by update() in
// two pieces and through the trait; the empty message is 0; the table's
// entries 1 and 128 (update from 0 over one byte) are the reflected polynomial's (0x77073096 and
// 0xEDB88320, as zlib's crc_table has them).
use std.math.crc32

const CHECK: [u8; 9] = "123456789"
const EMPTY: [u8; 0] = []

#[test]
fn check_value() {
    assert(crc32.of(&CHECK).block() == 0xCBF43926)
}

#[test]
fn in_pieces() {
    let c = crc32.update(0xFFFFFFFF, &CHECK[0..4])
    assert(crc32.update(c, &CHECK[4..9]) ^ 0xFFFFFFFF == 0xCBF43926)
}

#[test]
fn empty_is_zero() {
    assert(crc32.of(&EMPTY).block() == 0)
}

#[test]
fn table_entries() {
    let one: [u8; 1] = [1]
    let top: [u8; 1] = [0x80]
    assert(crc32.update(0, &one) == 0x77073096 && crc32.update(0, &top) == 0xEDB88320)
}

#[test]
fn through_the_trait() {
    var s = crc32.new()
    assert(s.checksum(&CHECK).block() == 0xCBF43926)
}
