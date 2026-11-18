// mote: sim --target rp2350 --until 1s
// hal.power.bootsel_after (docs/exec.md §13.2) and a reset meanwhile: the
// boot ROM's reboot armed 500 ms ahead leaves its BOOTSEL vector in the
// watchdog's scratch registers, which the boot ROM honours on any reset
// but power-on (datasheet §5.2.4), so the SYSRESETREQ of power.reset()
// right after takes the part into BOOTSEL at once (docs/sim_rp2.md §7.1),
// about 1.1 ms after the start (clock_init), not 500 ms later.
use hal.power

fn main() -> never {
    _ = power.bootsel_after(500)
    power.reset()
}
