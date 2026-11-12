// mote: build --sim --asm
// field_rmw by BFI and BFC on ARMv8-M Main (docs/thumb.md §6.10): a
// register every bit of which is a field, with no atomic aliases (outside
// the blocks of MEMORY's ALIASES), is read, its field replaced by one
// instruction, and written; BFC when the value is 0. A register whose
// other bits are all reserved is written whole, its reserved bits 0.
// The registers are in the PPB's external range, which the simulator does
// not model: main writes them only when v is not its initial value.
reg PORT @0xE0040000 : bits(u32) { mode: 4, speed: 4, level: 8, rest: 16 }
reg HALF @0xE0040004 : bits(u32) { mode: 4, _: 28 }

static var v: u32 = 0x1234

fn main() {
    if v != 0x1234 {
        PORT.speed = 9
        PORT.level = 0
        PORT.rest = v
        HALF.mode = 5
    }
}
