// mote: sim --until 2ms
// The guards' self-test (docs/hw.md §15, docs/security.md §8): the main
// stack's guard on the Cortex-M33's MPU and MSPLIM, on a board.
//
//   1. The first boot: dive's #[recursive(max_depth = 2)] is a lie, so
//      its 256-byte frames run core 0's stack down to its limit, the end
//      of the guard under it, 4 KB down at core 1's top (the core block
//      makes the stack that short, so the overflow takes a fraction of a
//      millisecond); the push past it is a stack overflow, which __guard
//      reports in the trap word and resets the part (SRAM survives the
//      reset; selftest.expect_trap() first disarms the watchdog, whose
//      boot vector would turn that reset into a reboot into BOOTSEL).
//      Should the stack get past the guard, it runs into core 1's and
//      the part crashes, and the watchdog is not there to bring it back.
//   2. The second boot: the boot record holds that trap, code 4 (Bounds)
//      with kind 3 (a stack overflow) and row 0 ('guard: core 0 stack',
//      mote size --mpu) in its low 12 bits, which hal.power's addr gives
//      shifted left by one: 0x600; else blink 1 (no trap), 2 (another
//      reason) or 3 (another kind or row).
//   3. The reboot into BOOTSEL 2 s after the second start.
//
// This golden runs the first boot (guard.run.sim both): the corpora run
// every check case and fail on a fault, so this one has a sim directive.
use selftest
use hal.{cpu, power}

static var depth: u32 = 0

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
    let c = selftest.start()
    match power.wake_cause() {
        Some(power.Cause.Trap(t)) => {
            await selftest.check(power.reason(&t) == power.Reason.Bounds, 2)
            await selftest.check(power.addr(&t) == 0x600, 3)
        }
        _ => {
            selftest.expect_trap()   // the reset, not the armed reboot into BOOTSEL
            depth = dive(1_000_000)
            await selftest.fail(1)
        }
    }
    await selftest.pass(&c, 2.s())
}
