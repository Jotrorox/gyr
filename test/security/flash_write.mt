// mote: sim --until 5ms
// A write to flash traps (docs/security.md §8): flash is one region, read
// and execute, so a store there is a MemManage fault (DACCVIOL, the
// address in MMFAR), whatever wrote it. As in overflow_data.mt the store
// is made by a routine the compiler does not see into (POKE's image in
// flash, found and called through the boot ROM intrinsics), as C code
// would make it. __guard names the flash row and resets; the second boot
// finds the trap in the boot record and stays.
use hal.cpu

static POKE: [u16; 2] = [0x6001, 0x4770]

fn poke_at(i: usize) -> u32 {
    var a: u32 = 0x10000000
    while !(cpu.rom_u16(a) == POKE[i] && cpu.rom_u16(a + 2) == POKE[i + 1]) { a += 2 }
    a | 1
}

fn main() -> never {
    if cpu.boot() & 0x8000 == 0 {
        _ = cpu.rom_call(poke_at((cpu.boot() >> 15) as usize), 0x10000100, 7, 0, 0)
    }
    loop {}
}
