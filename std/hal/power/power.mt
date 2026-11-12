// Power (doc.pdf, "Power and clocks"): sleep in one of the manifest's
// modes, a reset, and why the part started (docs/exec.md §6).

use hal.cpu
use hal.device.Wake
use hal.devices.attiny85.{MCUCR, Mode}

// Sleeps in `mode` (the manifest's enum Mode) until an interrupt wakes
// the part, then goes on; the register sequence of the ATtiny85: MCUCR's
// mode and SE in one write, `sleep`, SE cleared. wake_on names the
// sources the program counts on: #[wake] checks a constant list against
// the manifest's SLEEP, so a source that cannot wake the part from the
// mode is a compile error (docs/exec.md §6). On this part nothing has to
// be set up for them beyond their own interrupts.
#[wake(mode, wake_on)]
pub fn sleep(mode: Mode, wake_on: [Wake; ..8]) {
    MCUCR = MCUCR & 0xC7 | (mode as u8) << 3 | 0x20
    cpu.cpu_sleep(false)
    MCUCR.se = 0
}

// Resets the part: through the watchdog (its shortest timeout, 16 ms), or
// behind a micronucleus bootloader by a jump into it (hal.cpu.restart,
// docs/hw.md §5).
pub fn reset() -> never {
    cpu.restart()
    loop {}
}

// Why a trap stopped the program (docs/avr.md §7: the codes are the
// order of the IR's trap reasons, from 1; a failed assert shares
// Unreachable, a stale pool link Unwrap).
pub enum Reason { Overflow = 1, DivZero = 2, Shift = 3, Bounds = 4, Unreachable = 5, Cancelled = 6, Unwrap = 7 }

// A trap: the reserved word the trap handler wrote, which holds the
// reason and the word address of the check that failed.
pub struct Trap {
    word: u16,
}

pub fn reason(t: &Trap) -> Reason {
    match (t.word >> 12) & 7 {
        1 => Reason.Overflow,
        2 => Reason.DivZero,
        3 => Reason.Shift,
        4 => Reason.Bounds,
        5 => Reason.Unreachable,
        6 => Reason.Cancelled,
        _ => Reason.Unwrap,
    }
}

// The byte address of the failing check's trap call.
pub fn addr(t: &Trap) -> u16 { (t.word & 0x0FFF) << 1 }

// What restarted the part, when it was not switched on.
pub enum Cause {
    External,       // the RESET pin
    BrownOut,       // the supply dropped below the brown-out level
    Watchdog,       // the watchdog ran out (power.reset(), or a program's own)
    Trap(Trap),     // a trap: the handler reset the part through the watchdog
}

// Why the part started, as the startup read it at boot (doc.pdf:
// "power.wake_cause() answers at the next boot"): None after power-on,
// else the cause of the reset.
pub fn wake_cause() -> Option<Cause> {
    let w = cpu.boot()
    if w & 0x8000 != 0 { return Some(Cause.Trap(Trap { word: w })) }
    if w & 1 != 0 { return None }
    if w & 2 != 0 { return Some(Cause.External) }
    if w & 4 != 0 { return Some(Cause.BrownOut) }
    if w & 8 != 0 { return Some(Cause.Watchdog) }
    None
}
