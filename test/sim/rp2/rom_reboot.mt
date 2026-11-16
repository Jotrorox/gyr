// mote: sim --target rp2350 --until 5ms
// The boot ROM's stand-in (docs/sim_rp2.md §2.3) on the RP2350: the lookup
// of a function it does not have ('F' 'C', the flash's) gives 0; the
// reboot's address comes back for 'R' 'B' with the Arm Secure flag; and a
// reboot of type 0 (a normal one, not BOOTSEL) is a simulator error.
use hal.cpu

fn main() -> never {
    let lookup = cpu.rom_u16(0x16) as u32 | 1
    let none = cpu.rom_call(lookup, b'F' as u32 | (b'C' as u32) << 8, 4, 0, 0)
    let f = cpu.rom_call(lookup, b'R' as u32 | (b'B' as u32) << 8, 4, 0, 0)
    if none == 0 && f != 0 {
        _ = cpu.rom_call(f | 1, 0x0100, 10, 0, 0)
    }
    loop {}
}
