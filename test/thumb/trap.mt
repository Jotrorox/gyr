// mote: build --target rp2040 --asm
// A trap and the boot record (docs/thumb.md §7): the first boot finds no
// trap word (power-on: 1), so main adds past a u8's range and traps:
// __trap_overflow, then __trap writes the faulting bl's address and the
// trap word below the stack top and resets through AIRCR. The second boot
// finds the word (reason 1 in bits 12-14, bit 15 then set by the startup)
// and main stops. trap.run.sim runs it.
use hal.cpu

static var big: u8 = 200
static var word: u16 = 0

fn main() -> never {
    let w = cpu.boot()
    if w & 0x8000 != 0 {
        word = w
        loop {}
    }
    big = big + 100
    loop {}
}
