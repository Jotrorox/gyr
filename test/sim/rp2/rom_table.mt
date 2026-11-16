// mote: sim --target rp2040 --until 5ms
// The boot ROM's stand-in (docs/sim_rp2.md §2.3) on the RP2040: its lookup
// takes the table first, and one that is not in the boot ROM (an address
// in SRAM here) is a simulator error.
use hal.cpu

fn main() -> never {
    let lookup = cpu.rom_u16(0x18) as u32 | 1
    _ = cpu.rom_call(lookup, 0x2000_0000, b'U' as u32 | (b'B' as u32) << 8, 0, 0)
    loop {}
}
