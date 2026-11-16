// mote: build --target attiny85 -o /dev/null
// hal.cpu's boot ROM built-ins are a Cortex-M part's (docs/thumb.md
// §6.14): an AVR part has no such ROM, and the AVR backend refuses both.
use hal.cpu

fn main() -> never {
    // error@+1: a boot ROM built-in (hal.cpu's rom_u16 or rom_call: a Cortex-M part's) is not supported by the AVR backend
    let f = cpu.rom_u16(0x18) as u32
    // error@+1: a boot ROM built-in (hal.cpu's rom_u16 or rom_call: a Cortex-M part's) is not supported by the AVR backend
    _ = cpu.rom_call(f, 0, 0, 0, 0)
    loop {}
}
