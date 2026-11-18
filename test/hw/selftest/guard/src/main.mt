// mote: sim --until 2ms
// The guards' self-test (docs/hw.md §15, docs/security.md §8): the main
// stack's guard on the Cortex-M33's MPU and MSPLIM, on a board.
//
//   1. The first boot: dive's #[recursive(max_depth = 2)] is a lie, so
//      its 256-byte frames run core 0's stack down to its limit, the end
//      of the guard under it, 4 KB down at core 1's top (the core block
//      makes the stack that short, so the overflow takes a fraction of a
//      millisecond); the push past it is a stack overflow, which __guard
//      reports in the trap word and resets the part through the
//      manifest's system_reset, a watchdog reset of the whole system (on
//      the RP2350 AIRCR's SYSRESETREQ resets only the core, which the
//      board did not come back from; docs/thumb.md §7); SRAM survives the
//      reset. selftest.expect_trap() first disarms the watchdog, whose
//      boot vector would turn that reset into a reboot into BOOTSEL.
//      Should the stack get past the guard, it runs into core 1's and
//      the part crashes, and the watchdog is not there to bring it back.
//   2. The second boot: the boot record holds that trap, code 4 (Bounds)
//      with kind 3 (a stack overflow) and row 0 ('guard: core 0 stack',
//      mote size --mpu) in its low 12 bits, which hal.power's addr gives
//      shifted left by one: 0x600; else blink 1 (no trap), 2 (another
//      reason) or 3 (another kind or row).
//   4. A first boot that finds the watchdog's SCRATCH1 holding the mark
//      the first boot left before its dive: the reset came, but the trap
//      word did not survive it (SCRATCH1 does, datasheet §12.9.5), so it
//      fails rather than dive and reset for ever with the watchdog
//      disarmed. SCRATCH1 is cleared at both ends, so a later run starts
//      clean (a run cut off between the dive and the second boot leaves
//      the mark, and the next one fails check 4 once).
//   5. The reboot into BOOTSEL 2 s after the second start.
//
// This golden runs the first boot (guard.run.sim both): the corpora run
// every check case and fail on a fault, so this one has a sim directive.
use selftest
use hal.{cpu, power}

static var depth: u32 = 0

// SCRATCH1's mark of a dive under way ("guard" in ASCII).
const DIVING: u32 = 0x67756172

#[recursive(max_depth = 2)]
fn dive(k: u32) -> u32 {
    var pad: [u32; 64] = [k; 64]
    depth = k
    if k == 0 { pad[3] } else { dive(k - 1) +% pad[(k & 63) as usize] }
}

core 1 {
    loop { cpu.wfe() }
}

async fn main() {
    let mark = WATCHDOG_SCRATCH1 as u32
    WATCHDOG_SCRATCH1 = 0
    let c = selftest.start()
    match power.wake_cause() {
        Some(power.Cause.Trap(t)) => {
            await selftest.check(power.reason(&t) == power.Reason.Bounds, 2)
            await selftest.check(power.addr(&t) == 0x600, 3)
        }
        _ => {
            await selftest.check(mark != DIVING, 4)
            WATCHDOG_SCRATCH1 = DIVING
            selftest.expect_trap()   // the reset, not the armed reboot into BOOTSEL
            depth = dive(1_000_000)
            await selftest.fail(1)
        }
    }
    await selftest.pass(&c, 2.s())
}
