// The micro executor (doc.pdf, "Concurrency": Tier 0): at most 8 tasks,
// a ready mask, round-robin polling, and sleep when nothing is ready.
// async fn main runs on it: the compiler loads this module for a program
// whose main is async and starts run() at reset (docs/exec.md §1).
//
// Its state is the three I/O bytes of exec.event (docs/exec.md §3), so it
// costs no RAM. What it needs of the part, Timer0 and sleep control, is
// the manifest's exec_tick() and exec_sleep(); everything else is the device prelude's
// (GPIOR0..2, TIMER0_OVF), so it runs on any part whose manifest gives
// them (the ATtiny85, the ATmega328P).

use exec.event
use hal.cpu

// Built-ins that async lowering replaces (docs/exec.md §2): the number of
// task slots, and the poll of slot `slot` (a call of its task's poll
// function with the slot's state).
#[intrinsic] fn slots() -> u8
#[intrinsic] fn poll(slot: u8) -> bool

pub fn run() -> never {
    // The clock of timer.after, when a task can wait for time (the tick's
    // handler is bound), and the sleep mode it allows (docs/exec.md §4):
    // the manifest's exec_tick and exec_sleep. `sleep` sleeps from here on.
    let tick = cpu.bound(TIMER0_OVF.vector)
    if tick { exec_tick() }
    exec_sleep(if tick { Mode.Idle } else { Mode.PowerDown })
    loop {
        cpu.cli()
        let ev = GPIOR1 as u8
        GPIOR1 = 0
        GPIOR2 = ev
        if ev != 0 { GPIOR0 = 0 }   // something happened: every slot is ready
        if GPIOR0 as u8 == 0xFF >> (8 - slots()) {
            // Nothing is ready: sleep until an interrupt.
            cpu.cpu_sleep(true)
        } else {
            cpu.sei()
            if slots() > 0 { if GPIOR0.b0 == 0 { GPIOR0.b0 = 1; poll(0) } }
            if slots() > 1 { if GPIOR0.b1 == 0 { GPIOR0.b1 = 1; poll(1) } }
            if slots() > 2 { if GPIOR0.b2 == 0 { GPIOR0.b2 = 1; poll(2) } }
            if slots() > 3 { if GPIOR0.b3 == 0 { GPIOR0.b3 = 1; poll(3) } }
            if slots() > 4 { if GPIOR0.b4 == 0 { GPIOR0.b4 = 1; poll(4) } }
            if slots() > 5 { if GPIOR0.b5 == 0 { GPIOR0.b5 = 1; poll(5) } }
            if slots() > 6 { if GPIOR0.b6 == 0 { GPIOR0.b6 = 1; poll(6) } }
            if slots() > 7 { if GPIOR0.b7 == 0 { GPIOR0.b7 = 1; poll(7) } }
        }
    }
}
