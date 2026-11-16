// mote: ir --verify --target rp2350
// The boot ROM's built-ins (docs/ir.md §4, docs/thumb.md §6.14), in the
// manifest's rom_bootsel, which hal.power.bootsel() calls (docs/manifest.md
// §20.3), both inlined into main: rom_u16 reads the halfword at 0x16, the
// lookup's address, rom_call asks it for 'R' 'B' with the Arm Secure flag
// and calls what it gives with BOOTSEL after 10 ms. The RP2040's hook,
// which the corpora run this with, looks 'U' 'B' up through 0x18 and 0x14.
use hal.power

fn main() -> never {
    power.bootsel()
    loop {}
}
