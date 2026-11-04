// The micro executor (doc.pdf, "Concurrency": Tier 0): at most 8 tasks,
// a ready mask, round-robin polling, and sleep when nothing is ready.
// async fn main runs on it: the compiler loads this module for a program
// whose main is async and starts run() at reset (docs/exec.md §1).
//
// Its state is the three I/O bytes of exec.event (docs/exec.md §3), so it
// costs no RAM. It drives the ATtiny85's Timer0 and sleep control by name:
// it is written for that part.

use exec.event
use hal.cpu
use hal.devices.attiny85.{GPIOR0, GPIOR1, GPIOR2, MCUCR, Mode, TCCR0B, TIMER0_OVF, TIMSK}

// Built-ins that async lowering replaces (docs/exec.md §2): the number of
// task slots, and the poll of slot `slot` (a call of its task's poll
// function with the slot's state).
#[intrinsic] fn slots() -> u8
#[intrinsic] fn poll(slot: u8) -> bool

// The manifest's sleep modes, as MCUCR's sm bits (3 and 4).
const IDLE: u8 = (Mode.Idle as u8) << 3
const POWER_DOWN: u8 = (Mode.PowerDown as u8) << 3

pub fn run() -> never {
    // The clock of timer.after, when a task can wait for time (the tick's
    // handler is bound): Timer0 at clock / 64 with its overflow interrupt.
    // Timer0 runs in idle only, so then the executor sleeps in idle, else
    // in power-down (docs/exec.md §4). `sleep` sleeps from here on.
    // run is the first code after the startup, so these registers hold
    // their reset value, 0, and are written whole.
    let tick = cpu.bound(TIMER0_OVF.vector)
    if tick {
        TCCR0B = 3
        TIMSK = 0x02                // toie0
    }
    MCUCR = 0x20 | (if tick { IDLE } else { POWER_DOWN })   // se, and the mode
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
