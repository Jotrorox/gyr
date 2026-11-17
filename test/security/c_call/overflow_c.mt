// mote: sim --until 30ms
// A stack overflow through a C call with a lying stack bound (docs/security.md
// §8, the Done line of Phase 3 task 66): deep(n) in deep.o keeps 64 bytes a
// level, and mote.toml's [c] stack_bound says the call takes 32. mote stack
// believes the bound; the stack does not. The C code's pushes run the main
// stack down to MSPLIM, the end of its guard, where the push that would
// cross it is a stack overflow (STKOF): __guard names the main stack's guard
// in the trap word and resets. The second boot finds the trap in the boot
// record and stays. mote sim also says the stack went past mote stack's
// bound: the lie.
use hal.cpu

extern "C" {
    fn deep(n: u32) -> u32
}

static var depth: u32 = 0

fn main() -> never {
    if cpu.boot() & 0x8000 == 0 {
        depth = deep(100_000)
    }
    loop {}
}
