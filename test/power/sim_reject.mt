// mote: sim --target esp32c3 --until 3ms
// A sleep the RTC rejects (docs/sim_esp.md §15.1): the timer's alarm has
// passed (its main_timer_int_raw is set) and SLP_REJECT_CONF rejects a
// deep sleep for the timer's source, so sleep_en sets INT_RAW's
// slp_reject and SLP_REJECT_CAUSE (bit 3), and the core goes on.
use fmt
use hal.{power, usbjtag}

fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    power.wake_after(10.us())
    1.ms().spin()
    RTC_CNTL_DIG_PWC.dg_wrap_force_pu = 0
    RTC_CNTL_DIG_PWC.dg_wrap_pd_en = 1
    RTC_CNTL_WAKEUP_STATE.wakeup_ena = 1 << 3
    RTC_CNTL_SLP_REJECT_CONF.sleep_reject_ena = 1 << 3
    RTC_CNTL_SLP_REJECT_CONF.deep_slp_reject_en = 1
    RTC_CNTL_STATE0.sleep_en = 1
    while RTC_CNTL_INT_RAW_RTC.slp_reject_int_raw == 0 {}
    log.info("rejected, cause {}", RTC_CNTL_SLP_REJECT_CAUSE.reject_cause as u32)
    loop {}
}
