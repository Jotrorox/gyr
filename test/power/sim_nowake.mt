// mote: sim --target esp32c3 --until 1ms
// A deep sleep with no wake source would last until a reset
// (docs/sim_esp.md §15.1): a simulator error.
use hal.power

fn main() -> never {
    power.sleep(Mode.DeepSleep, wake_on = [])
}
