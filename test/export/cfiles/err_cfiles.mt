// mote: build --lib -o libx.a
// [c] names files: a library links no C of its own (docs/export.md §2).
extern "C" {
    fn crc32(data: &[u8]) -> u32
}

pub extern "C" fn mote_crc(data: &[u8]) -> u32 { crc32(data) }
