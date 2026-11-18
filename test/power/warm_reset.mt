// mote: sim --target rp2350 --until 5ms
// AIRCR.SYSRESETREQ on the RP2350 (docs/sim_rp2.md §3): "This resets
// only the core on which SYSRESETREQ is asserted, and not the wider
// system" (datasheet §3.7.5), so the boot ROM and the startup run again
// with the blocks as the program left them, but for those the boot ROM
// resets on every boot (RESETS' `warm`). The first boot (SCRATCH0 0: the
// watchdog's scratch registers survive the reset, §12.9.5) releases
// UART0 and asserts the reset; the second finds UART0 still released,
// else the assert would trap (a reset line more in the report). One
// reset, then the run ends by until.
fn main() -> never {
    let n = WATCHDOG_SCRATCH0 as u32
    WATCHDOG_SCRATCH0 = n + 1
    if n == 0 {
        RESETS_RESET.uart0 = 0
        while RESETS_RESET_DONE.uart0 == 0 {}
        AIRCR = 0x05FA0004
        loop {}
    }
    assert(n == 1 && RESETS_RESET.uart0 == 0)
    loop {}
}
