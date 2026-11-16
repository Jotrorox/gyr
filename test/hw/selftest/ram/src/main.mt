// mote: check
// The SRAM code self-test (docs/hw.md §15, docs/thumb.md §15): a #[ram]
// function, copied to SRAM by the startup and called far from flash, runs
// and takes the cycles mote timing gives it, counted by SysTick on the
// processor clock.
//
//   1. 1000 steps of a linear congruential generator from 0x12345678 give
//      0xed5f1c80;
//   2. the call takes 12 020 processor cycles within 10 %: mote timing's
//      13 + 12 a step (12 013, the same on the M33 and the M0+) and the far
//      call and SysTick's reads, all from SRAM, with no flash wait in them;
//   3. the reboot into BOOTSEL 3 s after the start.
use selftest

#[ram]
fn crunch(n: u32) -> u32 {
    var x: u32 = 0x12345678
    var i: u32 = 0
    while i < n {
        x = x *% 1664525 +% 1013904223
        i += 1
    }
    x
}

static var STEPS: u32 = 1000

async fn main() {
    let c = selftest.start()
    SYST_RVR = 0xFF_FFFF
    SYST_CVR = 0
    SYST_CSR = 5                     // on, the processor clock, no interrupt
    let a = SYST_CVR as u32
    let x = crunch(STEPS)
    let b = SYST_CVR as u32
    let cycles = (a -% b) & 0xFF_FFFF
    await selftest.check(x == 0xED5F1C80, 1)
    SYST_CSR = 0
    await selftest.check(cycles >= 10_800 && cycles <= 13_200, 2)
    await selftest.pass(&c, 3.s())
}
