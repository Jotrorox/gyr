// mote: sim --target esp32c3 --until 1ms
// A deep sleep the RTC timer wakes, with no alarm ahead (no
// power.wake_after first, docs/sim_esp.md §15.1): a simulator error.
use hal.power

fn main() -> never {
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
