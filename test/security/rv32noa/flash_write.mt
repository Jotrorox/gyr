// mote: sim --until 5ms
// A write to flash traps on rv32noa (docs/security.md §10), as on rv32full
// (../rv32/flash_write.mt): POKE's image in flash, sw a1, 0(a0) ; ret,
// called with the address 0x10000100, a store into flash's locked read
// and execute entry. The ESP32-C3's core writes the fault's address to
// mtval, which __guard reads: 'flash'. The second boot stays.
use hal.cpu

static POKE: [u16; 4] = [0x2023, 0x00b5, 0x8067, 0x0000]

fn poke_at(i: usize) -> u32 {
    var a: u32 = 0x10000000
    while !(cpu.rom_u16(a) == POKE[i] && cpu.rom_u16(a + 2) == POKE[i + 1] && cpu.rom_u16(a + 4) == POKE[i + 2]) { a += 2 }
    a
}

fn main() -> never {
    if cpu.boot() & 0x8000 == 0 {
        _ = cpu.rom_call(poke_at((cpu.boot() >> 15) as usize), 0x10000100, 7, 0, 0)
    }
    loop {}
}
