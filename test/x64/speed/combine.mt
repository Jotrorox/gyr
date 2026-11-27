// mote: build --asm
// Byte loads combined (docs/x64.md §5), with opt = "speed": le32's four
// shifted byte loads of k[off + 0..3] one 4-byte load at [rsp + j + 2]
// (the index through its adds of constants), be32's of b[i * 4 + 0..3] one
// load and a bswap. host_corpus runs it: main returns 0 when both agree
// with the bytes.
fn le32(b: &[u8; 8], off: usize) -> u32 {
    (b[off] as u32) | ((b[off + 1] as u32) << 8) | ((b[off + 2] as u32) << 16) | ((b[off + 3] as u32) << 24)
}

fn be32(b: &[u8], i: usize) -> u32 {
    (b[i * 4] as u32) << 24 | (b[i * 4 + 1] as u32) << 16 | (b[i * 4 + 2] as u32) << 8 | b[i * 4 + 3] as u32
}

fn main() -> u8 {
    var k: [u8; 8] = [0; 8]
    for i in 0..8 { k[i] = (i + 1) as u8 }
    var a: u32 = 0
    var c: u32 = 0
    for j in 0..2 {
        a = a +% le32(&k, j + 2)
        c = c +% be32(&k, j)
    }
    if a == 0x06050403 +% 0x07060504 && c == 0x01020304 +% 0x05060708 { 0 } else { 1 }
}
