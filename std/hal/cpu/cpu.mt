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

// Resets the part the way the board allows (docs/hw.md §5): the watchdog in
// reset mode with its shortest timeout, which the caller waits for; behind
// a micronucleus 1.x bootloader, which a watchdog reset leaves resetting
// every 16 ms, a jump into the bootloader with interrupts off and the I/O
// registers the program writes back at their reset values.
#[intrinsic] pub fn restart()

// A short critical section, in an ISR or anywhere (docs/exec.md §14.7):
// mask() gives the interrupt state (SREG on AVR, PRIMASK on a Cortex-M
// part) and turns interrupts off; unmask(s) puts that state back, so a
// section inside another, or in an ISR, leaves them as they were.
#[intrinsic] #[isr_safe] pub fn mask() -> u8
#[intrinsic] #[isr_safe] pub fn unmask(s: u8)

// A section that masks only the interrupts at NVIC priority `priority` and
// below (docs/exec.md §15.4): on ARMv8-M Main BASEPRI raised to it (never
// lowered), so the interrupts above it stay live; where there is no
// BASEPRI (ARMv6-M, AVR) every interrupt, as mask() does. unmask_to(s)
// puts back what mask_to gave.
#[intrinsic] #[isr_safe] pub fn mask_to(priority: u8) -> u8
#[intrinsic] #[isr_safe] pub fn unmask_to(s: u8)

// Between cores (docs/cores.md §5): sev() sets the event register of every
// core (a core waiting in wfe() goes on), wfe() waits for an event (or an
// interrupt) and clears it, fence() orders this core's memory accesses
// before it against those after it as the other core sees them (dmb). A
// part with one core has nothing to signal or order: all three are
// nothing there.
#[intrinsic] #[isr_safe] pub fn sev()
#[intrinsic] pub fn wfe()
#[intrinsic] #[isr_safe] pub fn fence()

// The core this code runs on (docs/cores.md §2): each core block is a
// program of its own, so the compiler knows it — 0 outside every core
// block, N in core N's. `if cpu.core_number() == 0 { … } else { … }` keeps only
// the branch of the program's core, so the HAL's per-core registers (a
// TIMER alarm, the IO bank's PROCn_INTE) cost a program nothing.
#[intrinsic] #[isr_safe] pub fn core_number() -> u8

// The boot ROM of a Cortex-M part (docs/thumb.md §6.14): a program does
// not have the ROM's code, only the addresses its datasheet gives, so the
// manifest's hooks that call a ROM function (rom_bootsel, docs/manifest.md
// §20.3) read its well-known pointers and table with rom_u16 and call what
// they find with rom_call. hal.power.bootsel() is how a program reaches
// it. The AVR backend refuses both: an AVR part has no such ROM.
//
// rom_u16(addr): the halfword at addr, which the program does not own (the
// boot ROM's pointers and function table): ldrh.
#[intrinsic] pub fn rom_u16(addr: u32) -> u16

// rom_call(f, a0, a1, a2, a3): calls the function at f (its address as the
// ROM gives it, the Thumb bit set) by the procedure call standard: a0..a3
// in r0..r3, r0 back, what a call clobbers clobbered (blx).
#[intrinsic] pub fn rom_call(f: u32, a0: u32, a1: u32, a2: u32, a3: u32) -> u32
