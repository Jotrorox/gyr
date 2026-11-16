// mote: build -o /dev/null
// A guard build's HardFault is the guards' (docs/security.md §6): every
// fault, a guard hit or not, enters __guard, which names it in the trap
// word and resets. A program that binds the vector itself is refused.
use hal.cpu

#[isr(HARDFAULT)]
fn on_fault() {
    cpu.sev()
}

fn main() -> never {
    loop { cpu.wfe() }
}
