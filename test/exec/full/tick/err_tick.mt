// mote: size --tasks
// A tick the RP2040's clock cannot count: one error, at mote.toml.
use hal.timer

async fn main() {
    await timer.after(1.ms())
}
