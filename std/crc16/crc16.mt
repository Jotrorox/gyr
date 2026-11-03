// CRC-16, most significant bit first: the family of CCITT-FALSE (init
// 0xFFFF) and XMODEM (init 0), both with polynomial 0x1021.
//
//     use crc16
//     const TABLE: [u16; 256] in flash = comptime crc16.build_table(0x1021)
//     let crc = crc16.compute(&TABLE, 0xFFFF, bytes)
//
// The table is built by the comptime interpreter; only update and
// compute run on the device.

// The lookup table for poly: entry i is the CRC of the byte i.
pub fn build_table(poly: u16) -> [u16; 256] {
    var table: [u16; 256] = [0; 256]
    for i in 0..256 {
        var crc: u16 = (i as u16) << 8
        for _ in 0..8 {
            if crc & 0x8000 != 0 {
                crc = (crc << 1) ^ poly
            } else {
                crc = crc << 1
            }
        }
        table[i] = crc
    }
    table
}

// One byte through the table.
pub fn update(table: &flash [u16; 256], crc: u16, byte: u8) -> u16 {
    let i = ((crc >> 8) as u8) ^ byte
    (crc << 8) ^ table[i as usize]
}

// The CRC of data, starting from init.
pub fn compute(table: &flash [u16; 256], init: u16, data: &[u8]) -> u16 {
    var crc: u16 = init
    for b in data {
        crc = update(table, crc, b)
    }
    crc
}
