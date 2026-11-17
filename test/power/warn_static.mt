// mote: check --target esp32c3
// The warning of docs/power.md §5: BOOTS is written, and the deep sleep
// forgets it; WAKES is in rtc_sram, which the sleep keeps, and LAST is
// never written. One warning per static, at its first write.
use hal.power

static var WAKES: u32 in rtc_sram = 0
static var BOOTS: u32 = 0
static var SEEN: [u8; 4] = [0; 4]
static LAST: u32 = 7

fn count() {
    BOOTS += 1
    SEEN[1] = 2
    BOOTS += 1
}

fn main() -> never {
    WAKES += 1
    count()
    power.wake_after(10.ms())
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
