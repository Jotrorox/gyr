// mote: check --layout
// wire: alignment 1, no padding, variable-size fields inline.
struct Header wire { magic: u16be, len: u8, body: [u8], crc: u8 }
