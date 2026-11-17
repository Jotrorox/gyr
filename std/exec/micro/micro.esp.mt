// The micro executor on an ESP part (docs/manifest.md §24.6): micro.arm.mt's
// loop, the same events in exec.event's statics, and the core's wfi for
// sleep (cpu_sleep: with interrupts masked a pending enabled interrupt
// still ends wfi on RISC-V, as on a Cortex-M). At most 8 tasks, a ready
// mask, round-robin polling, and sleep when nothing is ready. What it
// needs of the part is the manifest's exec_tick() (SYSTIMER's comparator
// 0 on the ESP32-C3) and the source SYSTIMER_TARGET0 hal.timer.tick binds.

use exec.event
use hal.cpu

// Built-ins that async lowering replaces (docs/exec.md §2): the number of
// task slots, and the poll of slot `slot`.
#[intrinsic] fn slots() -> u8
#[intrinsic] fn poll(slot: u8) -> bool

pub fn run() -> never {
    // The clock of timer.after, when a task can wait for time (the tick's
    // handler is bound): the manifest's exec_tick.
    if cpu.bound(SYSTIMER_TARGET0.vector) { exec_tick() }
    loop {
        cpu.cli()
        let ev = event.latch()
        var nr = event.not_ready()
        if ev != 0 { nr = 0 }   // something happened: every slot is ready
        if nr == 0xFF >> (8 - slots()) {
            // Nothing is ready: wfi with interrupts masked, which any
            // pending interrupt ends, then cpsie i takes it (no interrupt
            // is lost between the test and the sleep).
            event.set_not_ready(nr)
            cpu.cpu_sleep(true)
        } else {
            cpu.sei()
            if slots() > 0 { if nr & 1 == 0 { nr = nr | 1; event.set_not_ready(nr); poll(0) } }
            if slots() > 1 { nr = event.not_ready(); if nr & 2 == 0 { event.set_not_ready(nr | 2); poll(1) } }
            if slots() > 2 { nr = event.not_ready(); if nr & 4 == 0 { event.set_not_ready(nr | 4); poll(2) } }
            if slots() > 3 { nr = event.not_ready(); if nr & 8 == 0 { event.set_not_ready(nr | 8); poll(3) } }
            if slots() > 4 { nr = event.not_ready(); if nr & 16 == 0 { event.set_not_ready(nr | 16); poll(4) } }
            if slots() > 5 { nr = event.not_ready(); if nr & 32 == 0 { event.set_not_ready(nr | 32); poll(5) } }
            if slots() > 6 { nr = event.not_ready(); if nr & 64 == 0 { event.set_not_ready(nr | 64); poll(6) } }
            if slots() > 7 { nr = event.not_ready(); if nr & 128 == 0 { event.set_not_ready(nr | 128); poll(7) } }
        }
    }
}
