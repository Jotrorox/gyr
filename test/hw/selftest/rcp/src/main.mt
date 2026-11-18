// mote: check
// The self-test of the fpu fault (docs/hw.md §15.2): what the startup did
// before it or'ed the FPU's bits into CPACR, on purpose, so that a board
// shows its cause. Checks 1 and 2 hold; then coprocessor 7 (the
// redundancy coprocessor the boot ROM enables and its functions use) is
// cleared from CPACR as the startup's store of 0x00F00000 cleared it,
// after check 2 armed the watchdog (the arming is a boot ROM call too); the
// boot ROM's reboot of selftest.pass at 2 s then takes the NOCP
// UsageFault (datasheet §3.7.4.8.1), enabled here so that its handler
// takes it rather than the HardFault's spin; the handler fails an assert,
// a trap, and selftest's #[trap] hook sleeps; the watchdog check 2 armed
// brings the part back 8 + 2 s after the start: "stopped after check 2".
use selftest

static var A: f32 = 1.5

#[isr(USAGEFAULT)]
fn usage_fault() {
    assert(SHCSR.usgfaultena == 0)   // it is 1: a trap
}

async fn main() {
    let c = selftest.start()
    await selftest.check(A * 2.0 == 3.0, 1)
    SHCSR.usgfaultena = 1
    await selftest.check(CPACR.cp7 == 3, 2)
    CPACR.cp7 = 0
    await selftest.pass(&c, 2.s())
}
