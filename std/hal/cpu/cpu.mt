// The core's own instructions, as built-ins of the standard library
// (docs/exec.md §2): the micro executor and hal.power are written with
// them. A program does not use this module; doc.pdf gives Mote no
// construct for the interrupt flag, and hal.power is how a program sleeps.

// cli: interrupts off.
#[intrinsic] pub fn cli()

// sei: interrupts on.
#[intrinsic] pub fn sei()

// sleep, in the mode MCUCR selects; with sei = true it is `sei ; sleep`,
// so no interrupt can land between them (the instruction after sei runs
// before any interrupt): the executor tests its mask with interrupts off
// and sleeps without losing a wake.
#[intrinsic] pub fn cpu_sleep(sei: bool)

// The boot record (docs/exec.md §6): the reserved word at the top of
// SRAM, as the startup leaves it.
#[intrinsic] pub fn boot() -> u16

// Whether the program binds the interrupt vector `vector` (its number in
// the manifest's VECTORS), known once the compiler has found which
// handlers the program keeps: a constant (docs/exec.md §2). The micro
// executor starts its clock only when the tick's handler is bound.
#[intrinsic] pub fn bound(vector: u8) -> bool
