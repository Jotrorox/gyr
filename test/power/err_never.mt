// mote: check --target esp32c3
// LightSleep goes on after the sleep (POWER: reset_on_wake false), so the
// call is sleep's own type, () (docs/power.md §2).
use hal.power

fn nap() -> u32 {
    power.sleep(Mode.LightSleep, wake_on = [RTC_CORE])   // error@+0: expected u32, found ()
}

fn main() -> never {
    _ = nap()
    loop {}
}
