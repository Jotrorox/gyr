// mote: build --asm
// Byte loads and stores combined (docs/x64.md §5), with opt = "speed":
// le32's four shifted byte loads of k[off + 0..3] one 4-byte load at
// [rsp + j + 2] (the index through its adds of constants), be32's of
// b[i * 4 + 0..3] one load and a bswap; put_le32's four byte stores of
// v >> 8k one 4-byte store, put_be32's one store of the byte-swapped value.
// host_corpus runs it: main returns 0 when all agree with the bytes.
fn le32(b: &[u8; 8], off: usize) -> u32 {
    (b[off] as u32) | ((b[off + 1] as u32) << 8) | ((b[off + 2] as u32) << 16) | ((b[off + 3] as u32) << 24)
}

fn be32(b: &[u8], i: usize) -> u32 {
    (b[i * 4] as u32) << 24 | (b[i * 4 + 1] as u32) << 16 | (b[i * 4 + 2] as u32) << 8 | b[i * 4 + 3] as u32
}

fn put_le32(b: &mut [u8; 8], off: usize, v: u32) {
    b[off] = v as u8
    b[off + 1] = (v >> 8) as u8
    b[off + 2] = (v >> 16) as u8
    b[off + 3] = (v >> 24) as u8
}

fn put_be32(b: &mut [u8; 8], off: usize, v: u32) {
    b[off] = (v >> 24) as u8
    b[off + 1] = (v >> 16) as u8
    b[off + 2] = (v >> 8) as u8
    b[off + 3] = v as u8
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
    var o: [u8; 8] = [0; 8]
    for j in 0..2 {
        put_le32(&mut o, j * 4, 0x04030201 +% j as u32)
    }
    let le = o[0] == 1 && o[3] == 4 && o[4] == 2 && o[7] == 4
    for j in 0..1 { put_be32(&mut o, j + 2, a +% j as u32) }
    let be = o[2] == 0x0d && o[3] == 0x0b && o[4] == 0x09 && o[5] == 0x07
    if a == 0x06050403 +% 0x07060504 && c == 0x01020304 +% 0x05060708 && le && be { 0 } else { 1 }
}
