// mote: check --target esp32c3
// core.NAME on a part that names no cores (docs/cores.md §11).
use hal.power

fn main() -> never {
    power.sleep(Mode.DeepSleep, wake_on = [core.lp])   // error@+0: core.lp: hal.devices.esp32c3 has no constant CORE_LP, so its part names no such core (docs/cores.md §11)
}
