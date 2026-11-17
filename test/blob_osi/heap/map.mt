// mote: build --map -o /dev/null --strip
// The [c] blob_heap of mote.toml (docs/link.md §12) beside a linked
// archive: its 49152 bytes on a line of their own, after the objects'.
extern "C" fn crc32(data: &[u8]) -> u32

fn main() -> never {
    let s: [u8; 3] = [1, 2, 3]
    let _ = crc32(&s)
    loop {}
}
