// mote: build --target rv32full --sim --asm
// The compressed forms (docs/rv32.md §6.12): with C and opt = "size" (the
// default) every instruction the table of RV32C forms reaches is its
// 16-bit form: c.li, c.addi, c.mv, c.lw/c.sw, c.lwsp/c.swsp, c.beqz,
// c.j, c.jr; branches start short and grow where they do not reach.
// speed/compress.mt is the same program with none. compress.run.sim
// checks the Adler-32 of the table.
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
