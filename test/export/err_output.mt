// mote: build --lib --target rp2040 -o crc.hex
// The output of --lib is an archive or an object (docs/export.md §2).
pub extern "C" fn mote_one() -> u32 { 1 }
