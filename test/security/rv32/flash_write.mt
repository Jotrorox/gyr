// mote: sim --until 5ms
// A write to flash traps (docs/security.md §10): flash is a locked PMP
// entry, read and execute, so a store there is a store access fault,
// whatever wrote it. As on the RP2350 (../flash_write.mt) the store is made
// by a routine the compiler does not see into, POKE (sw a1, 0(a0) ; ret),
// its image in flash found with rom_u16 and called there with rom_call, as
// C code would make it. Hazard3's mtval reads 0, so __guard works the
// address out from the sw at mepc and the a0 it saved: 'flash'. The second
// boot finds the trap in the boot record and stays.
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
