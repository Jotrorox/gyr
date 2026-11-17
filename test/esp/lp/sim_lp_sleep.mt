// mote: sim --target esp32c6 --until 2ms
// The PMU's sleep_req is the HP core's own (docs/sim_esp.md §15.2): from
// the LP core it is a simulator error.
core lp {
    PMU_SLP_WAKEUP_CNTL0 = 1 << 31
    loop {}
}

fn main() -> never {
    core.lp.start()
    loop {}
}
