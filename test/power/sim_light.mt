// mote: sim --target esp32c3 --until 3ms
// task 59's first deep sleep, which a board showed wrong: sleep_en with
// dg_wrap_pd_en, and DIG_PWC's dg_wrap_force_pu left at its reset value 1
// (only ESP-IDF's application startup clears it). The digital domain
// stays up, so the sleep is a light one (docs/sim_esp.md §15.1): the
// core's clock stops, the RTC timer starts it again after 1 ms, and it
// goes on after the store with INT_RAW's slp_wakeup set: no reset (the
// cause is still 1, power-on), so the program never starts again.
use fmt
use hal.{power, usbjtag}

fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    power.wake_after(1.ms())
    RTC_CNTL_DIG_PWC.dg_wrap_pd_en = 1
    RTC_CNTL_WAKEUP_STATE.wakeup_ena = 1 << 3
    RTC_CNTL_SLP_REJECT_CONF = 0
    RTC_CNTL_INT_CLR_RTC = 3
    RTC_CNTL_STATE0.sleep_en = 1
    while RTC_CNTL_INT_RAW_RTC.slp_wakeup_int_raw == 0 {}
    log.info("still running, reset cause {}, woken by {}", RTC_CNTL_RESET_STATE.reset_cause_procpu as u32,
        RTC_CNTL_SLP_WAKEUP_CAUSE.wakeup_cause as u32)
    loop {}
}
