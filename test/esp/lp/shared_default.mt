// mote: ir --target esp32c6
// A shared static without `in` on the ESP32-C6 lives in the first region
// SHARED names, lp_sram, since the statics' own region (hp_sram) is not one
// both cores reach (docs/power.md §4, docs/cores.md §3).
use sync.Spsc

static q: shared Spsc<u8, 2> = Spsc.new()

core lp {
    loop {
        _ = q.try_push(1)
    }
}

fn main() -> never {
    core.lp.start()
    loop {
        _ = q.try_pop()
    }
}
