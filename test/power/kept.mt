// mote: ir --target esp32c3
// A static in rtc_sram (docs/power.md §4): in RAM for the type checker,
// its region printed after its space, no warning before the sleep.
use hal.power

static var WAKES: u32 in rtc_sram = 0

fn main() -> never {
    WAKES += 1
    power.wake_after(1.ms())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
