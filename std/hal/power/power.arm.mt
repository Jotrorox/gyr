// Power on a Cortex-M part (docs/exec.md §13): power.mt's interface. The
// core sleeps in WFI, which any enabled interrupt ends with every clock
// running: the manifest's one Mode, Idle, and no SLEEP table, so every
// wake source is one (#[wake] has nothing to check).

use hal.cpu
use hal.device.Wake

// Sleeps until an interrupt: wfi.
#[wake(mode, wake_on)]
pub fn sleep(mode: Mode, wake_on: [Wake; ..8]) {
    cpu.cpu_sleep(false)
}

// Resets the part: SYSRESETREQ through the core's AIRCR (hal.cpu.restart,
// docs/thumb.md §6.5), then waits for it.
pub fn reset() -> never {
    cpu.restart()
    loop {}
}

// Reboots into the boot ROM's USB boot, as holding BOOTSEL at power-up does
// (docs/exec.md §13.2): the part comes up as its USB drive (and PICOBOOT),
// ready for the next image. The manifest's rom_bootsel calls the boot
// ROM's function; this returns only when the part's boot ROM has none.
pub fn bootsel() { rom_bootsel() }

// Arms a reboot into USB boot ms milliseconds from now and returns at once
// (docs/exec.md §13.2): the watchdog counts the delay, so it comes even
// when the program hangs, faults or masks every interrupt, and a reset in
// the meantime (a trap's) boots into USB boot at once. A second call arms
// it again from its own time; bootsel() and bootsel_cancel() end it. False
// when the part's boot ROM has no such reboot (the RP2040's) or refused.
pub fn bootsel_after(ms: u32) -> bool { rom_bootsel_after(ms) }

// Disarms what bootsel_after armed: the watchdog stopped and its boot
// vector cleared, so a later reset boots the program again.
pub fn bootsel_cancel() { rom_bootsel_cancel() }

// Why a trap stopped the program (docs/thumb.md §7: the codes are
// docs/avr.md §7's; a failed assert shares Unreachable, a stale pool link
// Unwrap).
pub enum Reason { Overflow = 1, DivZero = 2, Shift = 3, Bounds = 4, Unreachable = 5, Cancelled = 6, Unwrap = 7 }

// A trap: the low half of the trap word the handler wrote, which holds
// the reason and the halfword offset of the check that failed.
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

// The byte offset, from the image's start and modulo 8 KB, of the failing
// check's trap call.
pub fn addr(t: &Trap) -> u16 { (t.word & 0x0FFF) << 1 }

// What restarted the part, when it was not switched on. The reset cause
// of a Cortex-M part is in its own registers, which the startup does not
// read (docs/thumb.md §7): only a trap is told apart.
pub enum Cause {
    External,
    BrownOut,
    Watchdog,
    Trap(Trap),
}

// Why the part started (doc.pdf: "power.wake_cause() answers at the next
// boot"): Some(Cause.Trap(t)) after a trap, else None.
pub fn wake_cause() -> Option<Cause> {
    let w = cpu.boot()
    if w & 0x8000 != 0 { return Some(Cause.Trap(Trap { word: w })) }
    None
}
