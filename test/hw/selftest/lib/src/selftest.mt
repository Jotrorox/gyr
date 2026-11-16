// mote: check --target rp2350
// How a self-test reports with nothing but USB (docs/hw.md §15): a pass
// reboots into the boot ROM's USB boot (BOOTSEL) at a time after the
// start the test states, so the host sees the drive come back then; a
// failed check never reboots, and the LED on GPIO25 blinks its number n
// (n short blinks, a pause, again) until someone holds BOOTSEL. The time
// is the 1 µs count of the part's TIMER, the full executor's clock.
use hal.{gpio, power, timer}

// A self-test's clock: the count at its start.
pub struct Clock {
    t0: u32,
}

pub fn start() -> Clock { Clock { t0: exec_now() } }

// Microseconds since the start.
pub fn us(c: &Clock) -> u32 { exec_now() -% c.t0 }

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

// Check n failed: n blinks of 150 ms with 300 ms between them, 1.5 s
// dark, for ever; the part stays in the program.
pub async fn fail(n: u8) -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        var k: u8 = 0
        while k < n {
            led.set(true)
            await timer.after(150.ms())
            led.set(false)
            await timer.after(300.ms())
            k += 1
        }
        await timer.after(1500.ms())
    }
}

// Fails with n unless ok.
pub async fn check(ok: bool, n: u8) {
    if !ok {
        await fail(n)
    }
}
