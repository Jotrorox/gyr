// mote: sim --target esp32c6 --until 1ms
// A deep sleep of the C6's HP core with no wake source enabled
// (docs/sim_esp.md §15.2): a simulator error.
use hal.power

fn main() -> never {
    power.sleep(Mode.DeepSleep, wake_on = [])
}
