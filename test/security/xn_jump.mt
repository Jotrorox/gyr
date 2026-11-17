// mote: sim --until 5ms
// A jump into SRAM that is not #[ram] code faults (docs/security.md §8):
// the RAM's regions are execute-never, so the fetch is a MemManage fault
// (IACCVIOL), which __guard reports with the stacked pc as its address.
// POKE is a static in SRAM (.data) holding a valid routine (str r1, [r0]
// ; bx lr); rom_call jumps to its address there, 0x20000000, and the
// fetch is refused before it runs.
use hal.cpu

static POKE: [u16; 2] = [0x6001, 0x4770]
static var sink: u32 = 0

fn main() -> never {
    sink = POKE[(cpu.boot() >> 15) as usize] as u32
    if cpu.boot() & 0x8000 == 0 {
        _ = cpu.rom_call(0x20000001, 0x20000100, 7, 0, 0)
    }
    loop {}
}
