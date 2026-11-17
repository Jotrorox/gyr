// mote: check --target esp32c6
// core.NAME names a core of CORES (docs/cores.md §11).
use hal.power

fn main() -> never {
    power.sleep(Mode.DeepSleep, wake_on = [core.xx])   // error@+0: core.xx: hal.devices.esp32c6 has no constant CORE_XX, so its part names no such core (docs/cores.md §11)
}
