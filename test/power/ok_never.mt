// mote: check --target esp32c3
// A sleep that resets is typed never (docs/power.md §2): the ESP32-C3's
// DeepSleep says reset_on_wake in POWER, so the call gives a u32 as well
// as any type, and main needs no loop after it.
use hal.power

fn nap(d: Duration) -> u32 {
    power.wake_after(d)
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}

fn main() -> never {
    _ = nap(1.s())
    power.sleep(Mode.DeepSleep, wake_on = [GPIO, RTC_CORE])
}
