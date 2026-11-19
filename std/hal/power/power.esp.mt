// Power on an ESP part (docs/power.md): power.mt's sleep, a reset, and why
// the part started, on the ESP32-C3's RTC and the ESP32-C6's PMU. Idle is
// the core's wfi; LightSleep is wfi too (the clocks are not stopped yet:
// docs/power.md §6); DeepSleep powers the core and its SRAM down, keeps
// the regions the manifest's POWER lists (rtc_sram, the C6's lp_sram) and
// ends in a reset: a call with Mode.DeepSleep is typed never
// (docs/power.md §2), and the startup tells the wake from every other boot
// by the manifest's WAKE_RESET.
//
//     static var WAKES: u32 in rtc_sram = 0
//     WAKES += 1
//     power.wake_after(1.s())
//     power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])

use hal.cpu
use hal.device.Wake

// Sleeps in `mode` until a source of wake_on wakes the part. #[wake]
// checks a constant list against the manifest's SLEEP (docs/exec.md §6);
// the manifest's deep_sleep turns the sources into its wake enables and
// does not return.
#[wake(mode, wake_on)]
pub fn sleep(mode: Mode, wake_on: [Wake; ..8]) {
    if mode == Mode.DeepSleep { deep_sleep(wake_on) }
    cpu.cpu_sleep(false)
}

// The timer that wakes the part from a sleep that resets: `d` from now,
// on the RTC's main timer (the C6's LP timer), which runs while the part
// sleeps. Its source in wake_on is the manifest's timer wake (RTC_CORE on
// the C3, LP_RTC_TIMER on the C6).
pub fn wake_after(d: Duration) { rtc_alarm(d) }

// The same timer one `period` after the alarm that ended the last sleep,
// so the wakes keep a fixed period however long each boot stays awake;
// one period from now after a cold boot, or when the period was missed
// (docs/power.md §2).
pub fn wake_every(period: Duration) { rtc_alarm_every(period) }

// What ended the sleep this boot wakes from (doc.pdf: "power.wake_cause()
// answers at the next boot"): the wake source, as wake_on names it, after
// a reset-on-wake sleep (core.lp on the C6 when its LP core asked), None
// after any other reset.
pub fn wake_cause() -> Option<Wake> { wake_source() }

// Wakes core `target` from the core that runs this (doc.pdf's
// power.wake(core.hp) on the C6's LP core: the PMU's trigger).
pub fn wake(target: Wake) { core_wake(target) }

// Resets the part (the manifest's RESET, hal.cpu.restart).
pub fn reset() -> never {
    cpu.restart()
    loop {}
}
