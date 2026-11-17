// mote: sim --until 30ms
// The #[trap] hook after a guard hit on rv32full (docs/security.md §10):
// __guard saves every register in its save area below the reserved words,
// works the address out, writes the trap word, sets sp to the hart's
// stack top (the faulting stack is full: the hook's frame there would be
// a second fault) and calls the hook with the word in a0. Here the main
// stack overflowed (overflow_main.mt's lying recursion); the hook records
// the reason in `seen` and waits, so __guard's reset
// never comes. hook.run.sim checks what it stored.
use hal.power.Trap

static var seen: u32 = 0
static var depth: u32 = 0

#[trap]
fn on_trap(t: Trap) {
    seen = t.reason() as u32
    while seen != 0 {}
}

#[recursive(max_depth = 4)]
fn dive(k: u32) -> u32 {
    depth = k
    if k == 0 { 0 } else { dive(k - 1) +% 1 }
}

fn main() -> never {
    depth = dive(1_000_000)
    loop {}
}
