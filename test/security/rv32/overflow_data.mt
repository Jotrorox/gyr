// mote: sim --until 5ms
// A data stack's guard on rv32full (docs/security.md §10): the guard above
// data stack 0 starts where the stack ends, 0x20000060 here (mote size
// --mpu). As on the RP2350 (../overflow_data.mt) the store is made the way
// C code handed a pointer past the array's end would make it: POKE's image
// in flash (sw a1, 0(a0) ; ret), found with rom_u16 and called with
// rom_call. The store access fault names the guard.
use hal.cpu

static POKE: [u16; 4] = [0x2023, 0x00b5, 0x8067, 0x0000]
static var sink: u32 = 0

fn poke_at(i: usize) -> u32 {
    var a: u32 = 0x10000000
    while !(cpu.rom_u16(a) == POKE[i] && cpu.rom_u16(a + 2) == POKE[i + 1] && cpu.rom_u16(a + 4) == POKE[i + 2]) { a += 2 }
    a
}

fn main() -> never {
    var xs: [u32; >..] = []
    for i in 0..12 { xs.push(i *% 3) }
    sink = xs[3]
    if cpu.boot() & 0x8000 == 0 {
        _ = cpu.rom_call(poke_at((cpu.boot() >> 15) as usize), 0x20000060, 7, 0, 0)
    }
    loop {}
}
