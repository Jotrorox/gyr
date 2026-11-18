// mote: sim --target esp32c3 --until 3000ms
// The simulated RC_SLOW runs at 150 kHz, not its nominal 136 kHz (the
// manifest's RTC_CNTL `hz`, docs/sim_esp.md §15.1), as a board's does
// (a SuperMini's about 149 kHz). An alarm 136 000 counts ahead, a second
// at the nominal clock, wakes the part after 0.907 s: what an uncalibrated
// wake_after did on the board, its 3 s periods 2.74 s. hal.power's
// wake_after calibrates first (TIMG0 counts 1024 slow cycles against the
// crystal, docs/power.md §2.1): its 1 s is 1.000 s.
use fmt
use hal.{power, usbjtag}

static var N: u32 in rtc_sram = 0

fn main() -> never {
    let _ = usbjtag.wait_host(1.s(), 400.ms())
    var log = fmt.logger(usbjtag.tx())
    log.info("boot {}", N)
    var tx = fmt.close(log)
    let _ = usbjtag.wait_sent(&mut tx, 100.ms())
    tx.leak()
    N += 1
    if N == 1 {
        // the nominal clock's second, by hand
        RTC_CNTL_TIME_UPDATE = 1 << 31
        let now = (RTC_CNTL_TIME_HIGH0.timer_value0_high as u64) << 32 | RTC_CNTL_TIME_LOW0 as u64
        let at = now + 136_000
        RTC_CNTL_SLP_TIMER0 = at as u32
        RTC_CNTL_SLP_TIMER1 = (at >> 32) as u32 & 0xFFFF | 1 << 16
    } else {
        power.wake_after(1.s())
    }
    power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])
}
