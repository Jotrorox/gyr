// mote: sim --target rp2350 --until 5ms
// hal.power.reset() on the RP2350 (docs/manifest.md §20.4): the
// manifest's system_reset, a watchdog reset with PSM_WDSEL selecting all
// but the oscillators (the pico-sdk's watchdog_reboot), resets the whole
// system, unlike AIRCR's SYSRESETREQ (warm_reset.mt). The first boot
// (SCRATCH0 0: it survives, datasheet §12.9.5) releases UART0 and resets;
// the second finds UART0 held again, else the assert would trap (a reset
// line more in the report). One reset, by the watchdog, then until.
use hal.power

fn main() -> never {
    let n = WATCHDOG_SCRATCH0 as u32
    WATCHDOG_SCRATCH0 = n + 1
    if n == 0 {
        RESETS_RESET.uart0 = 0
        while RESETS_RESET_DONE.uart0 == 0 {}
        power.reset()
    }
    assert(n == 1 && RESETS_RESET.uart0 == 1)
    loop {}
}
