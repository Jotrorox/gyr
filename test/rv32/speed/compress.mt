// mote: build --sim --asm
// ../compress.mt with opt = "speed" (mote.toml): no compressed form, every
// instruction 4 bytes; the same instructions otherwise.
// compress.run.sim checks the same sum.
static var data: [u8; 16] = [0x4d, 0x6f, 0x74, 0x65, 0x20, 0x6f, 0x6e, 0x20, 0x61, 0x6e, 0x20, 0x41, 0x54, 0x74, 0x69, 0x6e]
static var sum: u32 = 0

fn fold(p: &[u8]) -> u32 {
    var a: u32 = 1
    var b: u32 = 0
    for x in p {
        a = (a + x as u32) % 65521
        b = (b + a) % 65521
    }
    b << 16 | a
}

fn main() {
    sum = fold(&data)
}
