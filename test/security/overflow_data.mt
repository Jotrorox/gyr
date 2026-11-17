// mote: sim --until 5ms
// A data stack's guard (docs/security.md §8): the guard above data stack 0
// starts where the stack ends, 0x20000060 here (mote size --mpu). Safe
// Mote cannot write past a data stack (a push past a proven bound is not
// compiled, a checked push traps first), so the write is made the way C
// code would make it: through a routine the compiler does not see into.
// POKE's two halfwords (str r1, [r0] ; bx lr) have their image in flash,
// the .data image; poke_at finds them there with rom_u16 and rom_call
// calls them with the guard's address, as a C function handed a pointer
// past the array's end would store. The MemManage fault names the guard.
use hal.cpu

static POKE: [u16; 2] = [0x6001, 0x4770]
static var sink: u32 = 0

// The address of POKE's image in flash, with the Thumb bit; i is 0, from
// the boot record, so that POKE stays a static the program reads.
fn poke_at(i: usize) -> u32 {
    var a: u32 = 0x10000000
    while !(cpu.rom_u16(a) == POKE[i] && cpu.rom_u16(a + 2) == POKE[i + 1]) { a += 2 }
    a | 1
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
