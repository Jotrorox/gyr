// mote: sim --until 5ms
// A jump into SRAM that is not #[ram] code faults (docs/security.md §10):
// the RAM's PMP entry is read and write, never execute, so the fetch is an
// instruction access fault, which __guard reports with mepc, the fetch's
// address. POKE is a static in SRAM (.data) holding a valid routine (sw
// a1, 0(a0) ; ret); rom_call jumps to its address there, 0x20000000, and
// the fetch is refused before it runs.
use hal.cpu

static POKE: [u16; 4] = [0x2023, 0x00b5, 0x8067, 0x0000]
static var sink: u32 = 0

fn main() -> never {
    sink = POKE[(cpu.boot() >> 15) as usize] as u32
    if cpu.boot() & 0x8000 == 0 {
        _ = cpu.rom_call(0x20000000, 0x20000100, 7, 0, 0)
    }
    loop {}
}
