// mote: sim --target esp32c3 --until 1ms
// RTC_CNTL's sleep_en without dg_wrap_pd_en is a light sleep, which the
// model does not have (docs/sim_esp.md §14.1): a simulator error.
fn main() -> never {
    RTC_CNTL_STATE0.sleep_en = 1
    loop {}
}
