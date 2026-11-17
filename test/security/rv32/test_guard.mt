// mote: test
// mote test with guards on rv32full (docs/security.md §10): a test that
// hits a guard fails with the region named, as on the RP2350
// (../test_guard.mt). The first test passes; the second stores into flash
// through POKE (flash_write.mt), and the verdict names the flash row; the
// third overflows the main stack through a lying recursion bound and
// names the main stack's guard.
use hal.cpu

static POKE: [u16; 4] = [0x2023, 0x00b5, 0x8067, 0x0000]
static var depth: u32 = 0

fn poke_at(i: usize) -> u32 {
    var a: u32 = 0x10000000
    while !(cpu.rom_u16(a) == POKE[i] && cpu.rom_u16(a + 2) == POKE[i + 1] && cpu.rom_u16(a + 4) == POKE[i + 2]) { a += 2 }
    a
}

#[recursive(max_depth = 4)]
fn dive(k: u32) -> u32 {
    depth = k
    if k == 0 { 0 } else { dive(k - 1) +% 1 }
}

#[test]
fn passes() {
    assert(depth == 0)
}

// error@+2: guard trap: data access in 'flash' (row 1) in test writes_flash
#[test]
fn writes_flash() {
    _ = cpu.rom_call(poke_at(depth as usize), 0x10000100, 7, 0, 0)
}

// error@+2: guard trap: stack overflow in 'guard: main stack' (row 0) in test overflows
#[test]
fn overflows() {
    depth = dive(1_000_000)
}
