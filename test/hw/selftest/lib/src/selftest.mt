// mote: check --target rp2350
// How a self-test reports with nothing but USB (docs/hw.md §15): a pass
// reboots into the boot ROM's USB boot (BOOTSEL) at a time after the
// start the test states, so the host sees the drive come back then. The
// time is the 1 µs count of the part's TIMER, the full executor's clock.
// What does not pass comes back too, at a time that says how far it got
// (§15.2), where the part can arrange it:
//
//   - a hang, a fault or a trap after check n held (n = 0: before any):
//     8 + n seconds after the start (n at most 8). The watchdog counts
//     it: start() arms the boot ROM's reboot into BOOTSEL for 8 s, and
//     each check that holds with a new number arms it again for its own
//     time, counted from the start, so it comes whatever the program does
//     after (the RP2350; the RP2040's boot ROM has no delayed reboot, and
//     there the part stays in the program);
//   - check n failed: the LED on GPIO25 blinks n times (150 ms on, 300 ms
//     off, then 1.5 s dark), over and over, until 20 + n seconds after the
//     start, when the program reboots into BOOTSEL itself (both parts).
//     15 blinks: the boot ROM has no reboot function, and the blinking
//     goes on for ever.
use hal.{cpu, gpio, power, timer}

// When the watchdog brings back a test that stopped after check n, and
// when a failed check n reboots, in seconds after the start.
pub const HUNG_S: u32 = 8
pub const FAILED_S: u32 = 20
// The last check a hang can tell: the watchdog's 24-bit count of 1 µs
// ticks reaches 16.7 s (docs/hw.md §15.1).
pub const HUNG_MAX: u8 = 8

// The start, the last check that held, and whether a trap is to reset the
// part (expect_trap): statics, so a reset starts them again.
static var T0: u32 = 0
static var LAST: u8 = 0
static var TRAP_RESETS: bool = false

// A self-test's clock: the count at its start.
pub struct Clock {
    t0: u32,
}

// The start: the clock, and the watchdog armed for a hang before check 1.
pub fn start() -> Clock {
    let t0 = exec_now()
    T0 = t0
    LAST = 0
    arm(0)
    Clock { t0: t0 }
}

// Microseconds since the start.
pub fn us(c: &Clock) -> u32 { exec_now() -% c.t0 }

// The reboot into BOOTSEL armed for HUNG_S + n seconds after the start.
fn arm(n: u8) {
    let k = if n > HUNG_MAX { HUNG_MAX } else { n }
    let at = (HUNG_S + k as u32) * 1000
    let ms = (exec_now() -% T0) / 1000
    if ms < at {
        _ = power.bootsel_after(at - ms)
    }
}

// The check passed: waits until `at` after the start (at once when that
// has passed), then reboots into BOOTSEL. Should the boot ROM have no
// reboot, the LED blinks 15.
pub async fn pass(c: &Clock, at: Duration) -> never {
    let now = (us(c) as u64).us()
    if now < at {
        await timer.after(at - now)
    }
    power.bootsel()
    await fail(15)
}

// Check n failed: the watchdog disarmed, then n blinks of 150 ms with
// 300 ms between them and 1.5 s dark, until FAILED_S + n seconds after
// the start, when it reboots into BOOTSEL (the LED dark for the last
// stretch); without the boot ROM's reboot it blinks 15 for ever.
pub async fn fail(n: u8) -> never {
    power.bootsel_cancel()
    let led = gpio.pin(GPIO25).output()
    let back = (FAILED_S + n as u32) * 1_000_000
    var k: u8 = n
    loop {
        var b: u8 = 0
        while b < k {
            led.set(true)
            await timer.after(150.ms())
            led.set(false)
            await timer.after(300.ms())
            b += 1
        }
        await timer.after(1500.ms())
        let el = exec_now() -% T0
        if el +% (k as u32 * 450_000 + 1_500_000) >= back {
            if el < back {
                await timer.after(((back - el) as u64).us())
            }
            power.bootsel()
            k = 15
        }
    }
}

// Fails with n unless ok; when ok, n is the last check that held, and a
// new number arms the watchdog for its time.
pub async fn check(ok: bool, n: u8) {
    if !ok {
        await fail(n)
    }
    if n != LAST {
        LAST = n
        arm(n)
    }
}

// The next trap is meant to reset the part (the guard test's overflow,
// docs/security.md §8): the watchdog disarmed and its boot vector
// cleared, so the reset boots the program again rather than BOOTSEL, and
// the hook below lets the trap handler reset.
pub fn expect_trap() {
    power.bootsel_cancel()
    TRAP_RESETS = true
}

// A trap's hook (docs/thumb.md §7, docs/exec.md §6): the handler calls it
// with interrupts masked, before its reset. A trap no test expects stays
// here, asleep in WFE, so the watchdog brings the part back at the time of
// the last check that held, as a hang does; without the hook the reset
// would boot into BOOTSEL at once (the armed boot vector, datasheet
// §5.2.4) at a time that says nothing.
#[trap]
fn on_trap(t: power.Trap) {
    if TRAP_RESETS { return }
    loop { cpu.wfe() }
}
